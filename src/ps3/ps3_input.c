#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <io/kb.h>
#include <io/pad.h>

#include "../doomdef.h"
#include "../console.h"
#include "../d_event.h"
#include "../d_main.h"
#include "../d_netcmd.h"
#include "../doomstat.h"
#include "../g_input.h"
#include "../hu_stuff.h"
#include "../i_joy.h"
#include "../i_system.h"
#include "../keys.h"
#include "../m_menu.h"
#include "ps3_input.h"
#include "ps3_osk.h"

#define PS3_PAD_COUNT 7
#define PS3_PLAYER_COUNT 4
#define PS3_BUTTON_COUNT 13
#define PS3_HAT_COUNT 4

typedef struct
{
	INT32 port;
	UINT8 buttons[PS3_BUTTON_COUNT];
	UINT8 hats[PS3_HAT_COUNT];
	INT32 axes[2][2];
	UINT8 console_combo;
	UINT8 chat_combo;
} ps3_player_state_t;

static padData pad_cache[PS3_PAD_COUNT];
static boolean pad_cache_valid[PS3_PAD_COUNT];
static INT32 connected_ports[PS3_PAD_COUNT];
static INT32 connected_count;
static INT32 pad_initialized;
static INT32 keyboard_initialized;
static ps3_player_state_t player_state[PS3_PLAYER_COUNT];
static UINT64 rumble_expiry[PS3_PAD_COUNT];
static UINT8 rumble_active[PS3_PAD_COUNT];
static char joy_name[32];
static boolean suppress_events;
static KbInfo keyboard_info;
static KbData keyboard_data;
static INT32 keyboard_connected;
static INT32 keyboard_port = -1;
static UINT8 keyboard_current[256];
static UINT8 keyboard_previous[256];
static UINT8 keyboard_modifiers[6];
static UINT64 keyboard_last_seen[256];

static const INT32 keyboard_modifier_keys[6] = {
	KEY_LSHIFT, KEY_RSHIFT, KEY_LCTRL, KEY_RCTRL, KEY_LALT, KEY_RALT
};

static const INT32 button_keys[PS3_PLAYER_COUNT] = {
	KEY_JOY1, KEY_2JOY1, KEY_3JOY1, KEY_4JOY1
};
static const INT32 hat_keys[PS3_PLAYER_COUNT] = {
	KEY_HAT1, KEY_2HAT1, KEY_3HAT1, KEY_4HAT1
};
static const evtype_t joy_events[PS3_PLAYER_COUNT] = {
	ev_joystick, ev_joystick2, ev_joystick3, ev_joystick4
};

static UINT64 PS3_Milliseconds(void)
{
	UINT64 frequency = I_GetPrecisePrecision();
	UINT64 ticks = (UINT64)I_GetPreciseTime();
	if (!frequency)
		return 0;
	return (ticks / frequency) * 1000 + ((ticks % frequency) * 1000) / frequency;
}

static void PS3_SetMotor(INT32 port, UINT8 large, UINT8 small)
{
	padActParam act;
	memset(&act, 0, sizeof(act));
	act.large_motor = large;
	act.small_motor = small ? 1 : 0;
	ioPadSetActDirect(port, &act);
}

static void PS3_RumbleTick(UINT64 now)
{
	INT32 port;
	for (port = 0; port < PS3_PAD_COUNT; port++)
	{
		if (rumble_active[port] && now >= rumble_expiry[port])
		{
			PS3_SetMotor(port, 0, 0);
			rumble_active[port] = 0;
			rumble_expiry[port] = 0;
		}
	}
}

static void PS3_PostKey(evtype_t type, INT32 key)
{
	event_t event = {0};
	if (suppress_events)
		return;
	event.type = type;
	event.data1 = key;
	event.data2 = 0;
	event.data3 = 0;
	D_PostEvent(&event);
}

static void PS3_PostAxis(INT32 player, INT32 set, INT32 x, INT32 y)
{
	event_t event = {0};
	if (suppress_events)
		return;
	event.type = joy_events[player];
	event.data1 = set;
	event.data2 = x;
	event.data3 = y;
	D_PostEvent(&event);
}

static void PS3_ReleasePlayer(INT32 player)
{
	INT32 i;
	ps3_player_state_t *state = &player_state[player];
	for (i = 0; i < PS3_BUTTON_COUNT; i++)
		if (state->buttons[i])
			PS3_PostKey(ev_keyup, button_keys[player] + i);
	for (i = 0; i < PS3_HAT_COUNT; i++)
		if (state->hats[i])
			PS3_PostKey(ev_keyup, hat_keys[player] + i);
	for (i = 0; i < 2; i++)
		if (state->axes[i][0] || state->axes[i][1])
			PS3_PostAxis(player, i, 0, 0);
	memset(state->buttons, 0, sizeof(state->buttons));
	memset(state->hats, 0, sizeof(state->hats));
	memset(state->axes, 0, sizeof(state->axes));
	state->console_combo = 0;
	state->chat_combo = 0;
}

static INT32 PS3_ButtonState(const padData *data, INT32 button)
{
	switch (button)
	{
	case 0: return data->BTN_CROSS;
	case 1: return data->BTN_CIRCLE;
	case 2: return data->BTN_SQUARE;
	case 3: return data->BTN_TRIANGLE;
	case 4: return data->BTN_SELECT;
	case 5: return 0;
	case 6: return data->BTN_START;
	case 7: return data->BTN_L3;
	case 8: return data->BTN_R3;
	case 9: return data->BTN_L1;
	case 10: return data->BTN_R1;
	case 11: return data->BTN_L2 || data->PRE_L2 > 30;
	case 12: return data->BTN_R2 || data->PRE_R2 > 30;
	default: return 0;
	}
}

static INT32 PS3_ScaleAxis(UINT8 raw, INT32 scale, boolean gamepad_style)
{
	INT32 delta = (INT32)raw - 128;
	INT32 value = delta < 0 ? delta * JOYAXISRANGE / 128 : delta * JOYAXISRANGE / 127;
	if (value < -JOYAXISRANGE) value = -JOYAXISRANGE;
	if (value > JOYAXISRANGE) value = JOYAXISRANGE;
	if (gamepad_style)
	{
		if (value < -(JOYAXISRANGE / 2)) return -1;
		if (value > JOYAXISRANGE / 2) return 1;
		return 0;
	}
	if (scale > 1)
		value = (value / scale) * scale;
	return value;
}

static void PS3_UpdatePlayer(INT32 player, INT32 port, const padData *data)
{
	ps3_player_state_t *state = &player_state[player];
	INT32 buttons[PS3_BUTTON_COUNT];
	INT32 hats[PS3_HAT_COUNT];
	INT32 axes[2][2];
	INT32 i;
	INT32 scale;
	boolean gamepad_style;
	boolean chat_combo, open_chat;
	consvar_t *scale_var[PS3_PLAYER_COUNT] = {&cv_joyscale, &cv_joyscale2, &cv_joyscale3, &cv_joyscale4};
	JoyType_t *joy_type[PS3_PLAYER_COUNT] = {&Joystick, &Joystick2, &Joystick3, &Joystick4};

	if (state->port != port)
	{
		PS3_ReleasePlayer(player);
		state->port = port;
	}
	scale = scale_var[player]->value;
	gamepad_style = scale == 0;
	joy_type[player]->bGamepadStyle = gamepad_style;

	buttons[0] = PS3_ButtonState(data, 0);
	buttons[1] = PS3_ButtonState(data, 1);
	buttons[2] = PS3_ButtonState(data, 2);
	buttons[3] = PS3_ButtonState(data, 3);
	buttons[4] = PS3_ButtonState(data, 4);
	buttons[5] = PS3_ButtonState(data, 5);
	buttons[6] = PS3_ButtonState(data, 6);
	buttons[7] = PS3_ButtonState(data, 7);
	buttons[8] = PS3_ButtonState(data, 8);
	buttons[9] = PS3_ButtonState(data, 9);
	buttons[10] = PS3_ButtonState(data, 10);
	buttons[11] = PS3_ButtonState(data, 11);
	buttons[12] = PS3_ButtonState(data, 12);
	hats[0] = data->BTN_UP;
	hats[1] = data->BTN_DOWN;
	hats[2] = data->BTN_LEFT;
	hats[3] = data->BTN_RIGHT;
	axes[0][0] = PS3_ScaleAxis(data->ANA_L_H, scale, gamepad_style);
	axes[0][1] = PS3_ScaleAxis(data->ANA_L_V, scale, gamepad_style);
	axes[1][0] = PS3_ScaleAxis(data->ANA_R_H, scale, gamepad_style);
	axes[1][1] = PS3_ScaleAxis(data->ANA_R_V, scale, gamepad_style);

	{
		boolean console_combo = player == 0 && buttons[3] && buttons[4];
		if (console_combo && !state->console_combo)
		{
			if (state->buttons[3])
				PS3_PostKey(ev_keyup, button_keys[player] + 3);
			if (state->buttons[4])
				PS3_PostKey(ev_keyup, button_keys[player] + 4);
			PS3_PostKey(ev_keydown, gamecontrol[gc_console][0]);
			PS3_PostKey(ev_keyup, gamecontrol[gc_console][0]);
		}
		state->console_combo = (UINT8)console_combo;
	}

	// The talk key is a plain letter by default, so never send it to a menu, the console or an open chat.
	chat_combo = player == 0 && buttons[7] && buttons[8];
	open_chat = chat_combo && !state->chat_combo
		&& netgame && !menuactive && !chat_on && !CON_Ready();
	state->chat_combo = (UINT8)chat_combo;
	if (open_chat)
	{
		if (state->buttons[7])
			PS3_PostKey(ev_keyup, button_keys[player] + 7);
		if (state->buttons[8])
			PS3_PostKey(ev_keyup, button_keys[player] + 8);
		PS3_PostKey(ev_keydown, gamecontrol[gc_talkkey][0]);
		PS3_PostKey(ev_keyup, gamecontrol[gc_talkkey][0]);
	}

	for (i = 0; i < PS3_BUTTON_COUNT; i++)
	{
		boolean console_combo_button = player == 0 && (i == 3 || i == 4)
			&& buttons[3] && buttons[4];
		boolean chat_combo_button = open_chat && (i == 7 || i == 8);
		if (buttons[i] != state->buttons[i] && !console_combo_button && !chat_combo_button)
			PS3_PostKey(buttons[i] ? ev_keydown : ev_keyup, button_keys[player] + i);
		state->buttons[i] = (UINT8)buttons[i];
	}
	for (i = 0; i < PS3_HAT_COUNT; i++)
	{
		if (hats[i] != state->hats[i])
			PS3_PostKey(hats[i] ? ev_keydown : ev_keyup, hat_keys[player] + i);
		state->hats[i] = (UINT8)hats[i];
	}
	for (i = 0; i < 2; i++)
	{
		if (axes[i][0] != state->axes[i][0] || axes[i][1] != state->axes[i][1])
			PS3_PostAxis(player, i, axes[i][0], axes[i][1]);
		state->axes[i][0] = axes[i][0];
		state->axes[i][1] = axes[i][1];
	}
}

static INT32 PS3_KeyboardKey(UINT16 raw)
{
	if (raw >= 0x04 && raw <= 0x1d)
		return 'a' + raw - 0x04;
	if (raw >= 0x1e && raw <= 0x26)
		return '1' + raw - 0x1e;
	if (raw == 0x27)
		return '0';
	switch (raw)
	{
	case KB_RAWKEY_ENTER: return KEY_ENTER;
	case KB_RAWKEY_ESC: return KEY_ESCAPE;
	case KB_RAWKEY_BS: return KEY_BACKSPACE;
	case KB_RAWKEY_TAB: return KEY_TAB;
	case KB_RAWKEY_SPACE: return KEY_SPACE;
	case KB_RAWKEY_MINUS: return '-';
	case KB_RAWKEY_EQUAL_101: return '=';
	case KB_RAWKEY_LEFT_BRACKET_101: return '[';
	case KB_RAWKEY_RIGHT_BRACKET_101: return ']';
	case KB_RAWKEY_BACKSLASH_101: return '\\';
	case KB_RAWKEY_SEMICOLON: return ';';
	case KB_RAWKEY_QUOTATION_101: return '\'';
	case 0x35: return '`';
	case KB_RAWKEY_COMMA: return ',';
	case KB_RAWKEY_PERIOD: return '.';
	case KB_RAWKEY_SLASH: return '/';
	case KB_RAWKEY_CAPS_LOCK: return KEY_CAPSLOCK;
	case KB_RAWKEY_F1: return KEY_F1;
	case KB_RAWKEY_F2: return KEY_F2;
	case KB_RAWKEY_F3: return KEY_F3;
	case KB_RAWKEY_F4: return KEY_F4;
	case KB_RAWKEY_F5: return KEY_F5;
	case KB_RAWKEY_F6: return KEY_F6;
	case KB_RAWKEY_F7: return KEY_F7;
	case KB_RAWKEY_F8: return KEY_F8;
	case KB_RAWKEY_F9: return KEY_F9;
	case KB_RAWKEY_F10: return KEY_F10;
	case KB_RAWKEY_F11: return KEY_F11;
	case KB_RAWKEY_F12: return KEY_F12;
	case KB_RAWKEY_SCROLL_LOCK: return KEY_SCROLLLOCK;
	case KB_RAWKEY_PAUSE: return KEY_PAUSE;
	case KB_RAWKEY_INSERT: return KEY_INS;
	case KB_RAWKEY_HOME: return KEY_HOME;
	case KB_RAWKEY_PAGE_UP: return KEY_PGUP;
	case KB_RAWKEY_DELETE: return KEY_DEL;
	case KB_RAWKEY_END: return KEY_END;
	case KB_RAWKEY_PAGE_DOWN: return KEY_PGDN;
	case KB_RAWKEY_RIGHT_ARROW: return KEY_RIGHTARROW;
	case KB_RAWKEY_LEFT_ARROW: return KEY_LEFTARROW;
	case KB_RAWKEY_DOWN_ARROW: return KEY_DOWNARROW;
	case KB_RAWKEY_UP_ARROW: return KEY_UPARROW;
	case KB_RAWKEY_NUM_LOCK: return KEY_NUMLOCK;
	case KB_RAWKEY_KPAD_SLASH: return KEY_KPADSLASH;
	case KB_RAWKEY_KPAD_ASTERISK: return '*';
	case KB_RAWKEY_KPAD_MINUS: return KEY_MINUSPAD;
	case KB_RAWKEY_KPAD_PLUS: return KEY_PLUSPAD;
	case KB_RAWKEY_KPAD_ENTER: return KEY_ENTER;
	case KB_RAWKEY_KPAD_1: return KEY_KEYPAD1;
	case KB_RAWKEY_KPAD_2: return KEY_KEYPAD2;
	case KB_RAWKEY_KPAD_3: return KEY_KEYPAD3;
	case KB_RAWKEY_KPAD_4: return KEY_KEYPAD4;
	case KB_RAWKEY_KPAD_5: return KEY_KEYPAD5;
	case KB_RAWKEY_KPAD_6: return KEY_KEYPAD6;
	case KB_RAWKEY_KPAD_7: return KEY_KEYPAD7;
	case KB_RAWKEY_KPAD_8: return KEY_KEYPAD8;
	case KB_RAWKEY_KPAD_9: return KEY_KEYPAD9;
	case KB_RAWKEY_KPAD_0: return KEY_KEYPAD0;
	case KB_RAWKEY_KPAD_PERIOD: return KEY_KPADDEL;
	case KB_RAWKEY_APPLICATION: return KEY_MENU;
	default: return KEY_NULL;
	}
}

static void PS3_KeyboardReleaseAll(void)
{
	INT32 i;
	for (i = 1; i < 256; i++)
		if (keyboard_previous[i])
		{
			INT32 key = PS3_KeyboardKey((UINT16)i);
			if (key != KEY_NULL)
				PS3_PostKey(ev_keyup, key);
		}
	for (i = 0; i < 6; i++)
		if (keyboard_modifiers[i])
			PS3_PostKey(ev_keyup, keyboard_modifier_keys[i]);
	memset(keyboard_current, 0, sizeof(keyboard_current));
	memset(keyboard_previous, 0, sizeof(keyboard_previous));
	memset(keyboard_modifiers, 0, sizeof(keyboard_modifiers));
	memset(keyboard_last_seen, 0, sizeof(keyboard_last_seen));
	shiftdown = ctrldown = altdown = 0;
	capslock = false;
}

static void PS3_KeyboardFrame(boolean sync_only)
{
	INT32 i, found_port = -1;
	UINT64 now = PS3_Milliseconds();
	boolean modifiers[6];
	if (sync_only)
	{
		shiftdown = ctrldown = altdown = 0;
		capslock = false;
	}
	if (!keyboard_initialized || ioKbGetInfo(&keyboard_info) != 0)
		return;
	for (i = 0; i < MAX_KB_PORT_NUM; i++)
		if (keyboard_info.status[i])
		{
			found_port = i;
			break;
		}
	if (found_port < 0)
	{
		if (keyboard_connected)
		{
			if (!sync_only)
				PS3_KeyboardReleaseAll();
			else
			{
				memset(keyboard_current, 0, sizeof(keyboard_current));
				memset(keyboard_previous, 0, sizeof(keyboard_previous));
				memset(keyboard_modifiers, 0, sizeof(keyboard_modifiers));
				memset(keyboard_last_seen, 0, sizeof(keyboard_last_seen));
			}
			keyboard_connected = 0;
			keyboard_port = -1;
		}
		if (sync_only)
		{
			shiftdown = ctrldown = altdown = 0;
			capslock = false;
		}
		return;
	}
	if (!keyboard_connected || found_port != keyboard_port)
	{
		if (keyboard_connected)
		{
			if (!sync_only)
				PS3_KeyboardReleaseAll();
			else
			{
				memset(keyboard_current, 0, sizeof(keyboard_current));
				memset(keyboard_previous, 0, sizeof(keyboard_previous));
				memset(keyboard_modifiers, 0, sizeof(keyboard_modifiers));
				memset(keyboard_last_seen, 0, sizeof(keyboard_last_seen));
			}
		}
		ioKbSetCodeType(found_port, KB_CODETYPE_RAW);
		ioKbSetReadMode(found_port, KB_RMODE_PACKET);
		ioKbClearBuf(found_port);
		memset(keyboard_current, 0, sizeof(keyboard_current));
		memset(keyboard_previous, 0, sizeof(keyboard_previous));
		memset(keyboard_modifiers, 0, sizeof(keyboard_modifiers));
		memset(keyboard_last_seen, 0, sizeof(keyboard_last_seen));
		keyboard_port = found_port;
		keyboard_connected = 1;
	}
	if (ioKbRead(keyboard_port, &keyboard_data) != 0)
		return;

	if (keyboard_data.nb_keycode > 0)
	{
		memset(keyboard_current, 0, sizeof(keyboard_current));
		for (i = 0; i < keyboard_data.nb_keycode && i < MAX_KEYCODES; i++)
		{
			UINT16 raw = keyboard_data.keycode[i] & (UINT16)~(KB_RAWDAT | KB_KEYPAD);
			if (raw > 0 && raw < 256)
			{
				keyboard_current[raw] = 1;
				keyboard_last_seen[raw] = now;
			}
		}
	}
	else
		for (i = 1; i < 256; i++)
			if (keyboard_current[i] && now - keyboard_last_seen[i] > 2000)
				keyboard_current[i] = 0;
	modifiers[0] = keyboard_data.mkey._KbMkeyU._KbMkeyS.l_shift;
	modifiers[1] = keyboard_data.mkey._KbMkeyU._KbMkeyS.r_shift;
	modifiers[2] = keyboard_data.mkey._KbMkeyU._KbMkeyS.l_ctrl;
	modifiers[3] = keyboard_data.mkey._KbMkeyU._KbMkeyS.r_ctrl;
	modifiers[4] = keyboard_data.mkey._KbMkeyU._KbMkeyS.l_alt;
	modifiers[5] = keyboard_data.mkey._KbMkeyU._KbMkeyS.r_alt;

	if (!sync_only)
	{
		for (i = 1; i < 256; i++)
			if (keyboard_current[i] != keyboard_previous[i])
			{
				INT32 key = PS3_KeyboardKey((UINT16)i);
				if (key != KEY_NULL)
					PS3_PostKey(keyboard_current[i] ? ev_keydown : ev_keyup, key);
			}
		for (i = 0; i < 6; i++)
			if (modifiers[i] != keyboard_modifiers[i])
				PS3_PostKey(modifiers[i] ? ev_keydown : ev_keyup, keyboard_modifier_keys[i]);
		shiftdown = (modifiers[0] ? 1 : 0) | (modifiers[1] ? 2 : 0);
		ctrldown = (modifiers[2] ? 1 : 0) | (modifiers[3] ? 2 : 0);
		altdown = (modifiers[4] ? 1 : 0) | (modifiers[5] ? 2 : 0);
		capslock = keyboard_data.led._KbLedU._KbLedS.caps_lock;
	}
	else
	{
		shiftdown = ctrldown = altdown = 0;
		capslock = false;
	}

	memcpy(keyboard_previous, keyboard_current, sizeof(keyboard_previous));
	for (i = 0; i < 6; i++)
		keyboard_modifiers[i] = modifiers[i];
}

static void PS3_KeyboardInit(void)
{
	memset(keyboard_current, 0, sizeof(keyboard_current));
	memset(keyboard_previous, 0, sizeof(keyboard_previous));
	memset(keyboard_modifiers, 0, sizeof(keyboard_modifiers));
	memset(keyboard_last_seen, 0, sizeof(keyboard_last_seen));
	keyboard_connected = 0;
	keyboard_port = -1;
	keyboard_initialized = ioKbInit(MAX_KB_PORT_NUM) == 0;
}

static void PS3_KeyboardShutdown(void)
{
	if (!keyboard_initialized)
		return;
	PS3_KeyboardReleaseAll();
	ioKbEnd();
	keyboard_initialized = 0;
	keyboard_connected = 0;
}

static INT32 PS3_PlayerJoystick(INT32 player)
{
	switch (player)
	{
	case 0: return cv_usejoystick.value;
	case 1: return cv_usejoystick2.value;
	case 2: return cv_usejoystick3.value;
	default: return cv_usejoystick4.value;
	}
}

static void PS3_Tactile(INT32 player, const JoyFF_t *effect)
{
	INT32 selected = PS3_PlayerJoystick(player) - 1;
	INT32 port, magnitude, duration_ms;
	UINT64 now;
	if (!pad_initialized || !effect || selected < 0 || selected >= connected_count)
		return;
	port = connected_ports[selected];
	magnitude = effect->Magnitude;
	if (magnitude < 0) magnitude = -magnitude;
	if (magnitude > 10000) magnitude = 10000;
	duration_ms = (INT32)((effect->Duration + 999U) / 1000U);
	if (!duration_ms || !magnitude)
	{
		PS3_SetMotor(port, 0, 0);
		rumble_active[port] = 0;
		rumble_expiry[port] = 0;
		return;
	}
	PS3_SetMotor(port, (UINT8)(magnitude * 255 / 10000), 1);
	now = PS3_Milliseconds();
	rumble_expiry[port] = now + (UINT32)duration_ms;
	rumble_active[port] = 1;
}

void PS3_Input_Init(void)
{
	INT32 i;
	memset(pad_cache, 0, sizeof(pad_cache));
	memset(pad_cache_valid, 0, sizeof(pad_cache_valid));
	memset(rumble_expiry, 0, sizeof(rumble_expiry));
	memset(rumble_active, 0, sizeof(rumble_active));
	memset(player_state, 0, sizeof(player_state));
	connected_count = 0;
	for (i = 0; i < PS3_PLAYER_COUNT; i++)
		player_state[i].port = -1;
	ioPadInit(PS3_PAD_COUNT);
	pad_initialized = 1;
	for (i = 0; i < PS3_PAD_COUNT; i++)
		ioPadSetPressMode(i, PAD_PRESS_MODE_ON);
	PS3_KeyboardInit();
}

void PS3_Input_Frame(void)
{
	padInfo info;
	INT32 i, player;
	INT32 selected[PS3_PLAYER_COUNT];
	UINT64 now = PS3_Milliseconds();
	static boolean osk_was_open;
	boolean osk_open;
	boolean sync_only;
	if (!pad_initialized)
		return;
	osk_open = PS3_OSK_IsOpen();
	sync_only = osk_open || osk_was_open;
	if (sync_only && !osk_was_open)
	{
		for (player = 0; player < PS3_PLAYER_COUNT; player++)
			PS3_ReleasePlayer(player);
		PS3_KeyboardReleaseAll();
	}
	osk_was_open = osk_open;
	suppress_events = sync_only;
	PS3_KeyboardFrame(sync_only);
	if (ioPadGetInfo(&info) != 0)
		memset(&info, 0, sizeof(info));
	connected_count = 0;
	for (i = 0; i < PS3_PAD_COUNT; i++)
	{
		if (info.status[i])
		{
			padData current;
			connected_ports[connected_count++] = i;
			memset(&current, 0, sizeof(current));
			// len 0 means no change since the last read, so the cached state still holds.
			if (ioPadGetData(i, &current) != 0)
				pad_cache_valid[i] = false;
			else if (current.len)
			{
				pad_cache[i] = current;
				pad_cache_valid[i] = true;
			}
		}
		else
		{
			pad_cache_valid[i] = false;
			if (rumble_active[i])
			{
				PS3_SetMotor(i, 0, 0);
				rumble_active[i] = 0;
				rumble_expiry[i] = 0;
			}
		}
	}
	PS3_RumbleTick(now);
	for (player = 0; player < PS3_PLAYER_COUNT; player++)
		selected[player] = PS3_PlayerJoystick(player) - 1;
	for (player = 0; player < PS3_PLAYER_COUNT; player++)
	{
		INT32 slot = selected[player];
		INT32 port;
		if (slot < 0 || slot >= connected_count)
		{
			if (player_state[player].port != -1)
			{
				PS3_ReleasePlayer(player);
				player_state[player].port = -1;
			}
			continue;
		}
		port = connected_ports[slot];
		if (player_state[player].port != port)
		{
			PS3_ReleasePlayer(player);
			player_state[player].port = port;
		}
		if (pad_cache_valid[port])
			PS3_UpdatePlayer(player, port, &pad_cache[port]);
		else
			PS3_ReleasePlayer(player);
	}
	suppress_events = false;
}

void PS3_Input_Shutdown(void)
{
	INT32 i;
	PS3_KeyboardShutdown();
	if (!pad_initialized)
		return;
	for (i = 0; i < PS3_PAD_COUNT; i++)
		PS3_SetMotor(i, 0, 0);
	ioPadEnd();
	pad_initialized = 0;
	connected_count = 0;
	suppress_events = false;
}

void I_InitJoystick(void) { }
void I_InitJoystick2(void) { }
void I_InitJoystick3(void) { }
void I_InitJoystick4(void) { }

static void PS3_JoyScale(INT32 player, consvar_t *scale, JoyType_t *joy)
{
	joy->bGamepadStyle = scale->value == 0;
	(void)player;
}

void I_JoyScale(void) { PS3_JoyScale(0, &cv_joyscale, &Joystick); }
void I_JoyScale2(void) { PS3_JoyScale(1, &cv_joyscale2, &Joystick2); }
void I_JoyScale3(void) { PS3_JoyScale(2, &cv_joyscale3, &Joystick3); }
void I_JoyScale4(void) { PS3_JoyScale(3, &cv_joyscale4, &Joystick4); }

INT32 I_NumJoys(void) { return connected_count; }

const char *I_GetJoyName(INT32 joyindex)
{
	if (joyindex < 1 || joyindex > connected_count)
		return "";
	snprintf(joy_name, sizeof(joy_name), "DualShock 3 #%d", joyindex);
	return joy_name;
}

void I_StartupMouse(void) { }
void I_StartupMouse2(void) { }

void I_Tactile(FFType type, const JoyFF_t *effect) { (void)type; PS3_Tactile(0, effect); }
void I_Tactile2(FFType type, const JoyFF_t *effect) { (void)type; PS3_Tactile(1, effect); }
void I_Tactile3(FFType type, const JoyFF_t *effect) { (void)type; PS3_Tactile(2, effect); }
void I_Tactile4(FFType type, const JoyFF_t *effect) { (void)type; PS3_Tactile(3, effect); }
