#include <stdio.h>
#include <string.h>

#include <sys/memory.h>
#include <sysutil/osk.h>
#include <sysutil/sysutil.h>

#include "../d_main.h"
#include "../keys.h"
#include "ps3_osk.h"
#include "ps3_platform.h"

#define PS3_OSK_CONTAINER_BYTES (4u * 1024u * 1024u)
#define PS3_OSK_TEXT_MAX 256


typedef enum
{
	ps3_osk_idle,
	ps3_osk_opening,
	ps3_osk_running,
	ps3_osk_done,
	ps3_osk_closing
} ps3_osk_state_t;

static ps3_osk_state_t osk_state;
static sys_mem_container_t osk_container;
static boolean osk_container_valid;
static ps3_osk_mode_t osk_mode;
static u16 osk_message[PS3_OSK_TEXT_MAX];
static u16 osk_result[PS3_OSK_TEXT_MAX];
static oskCallbackReturnParam osk_return;

static void ps3_ascii_to_ucs2(const char *source, u16 *destination, INT32 capacity)
{
	INT32 i = 0;
	if (!source)
		source = "";
	while (i < capacity - 1 && *source)
	{
		UINT8 character = (UINT8)*source++;
		if (character >= 32 && character <= 126)
			destination[i++] = (u16)character;
	}
	destination[i] = 0;
}

static void ps3_post_key(evtype_t type, INT32 key)
{
	event_t event = {0};
	event.type = type;
	event.data1 = key;
	D_PostEvent(&event);
}

static void ps3_post_typed_key(INT32 key)
{
	ps3_post_key(ev_keydown, key);
	ps3_post_key(ev_keyup, key);
}

static void ps3_deliver_result(void)
{
	INT32 i, length = osk_return.len;
	boolean accepted = osk_return.res == OSK_OK || osk_return.res == OSK_NO_TEXT;
	evtype_t type = osk_mode == PS3_OSK_CONSOLE ? ev_console : ev_keydown;

	if (!accepted)
	{
		if (osk_mode == PS3_OSK_CHAT
		 && (osk_return.res == OSK_CANCELED || osk_return.res == OSK_ABORT))
			ps3_post_typed_key(KEY_ESCAPE);
		return;
	}

	if (length < 0)
		length = 0;
	if (length > PS3_OSK_TEXT_MAX - 1)
		length = PS3_OSK_TEXT_MAX - 1;

	if (osk_mode == PS3_OSK_MENU)
		ps3_post_typed_key(KEY_DEL);

	for (i = 0; i < length && osk_return.str && osk_return.str[i]; i++)
	{
		INT32 character = (INT32)osk_return.str[i];
		if (character < 32 || character > 126)
			continue;
		if (type == ev_console)
		{
			event_t event = {0};
			event.type = ev_console;
			event.data1 = character;
			D_PostEvent(&event);
		}
		else
			ps3_post_typed_key(character);
	}

	if (type == ev_console)
	{
		event_t event = {0};
		event.type = ev_console;
		event.data1 = KEY_ENTER;
		D_PostEvent(&event);
	}
	else
		ps3_post_typed_key(KEY_ENTER);
}

void PS3_OSK_Init(void)
{
#ifdef PS3_DEBUG
	char message[80];
	snprintf(message, sizeof(message), "[osk] container allocation=%u bytes",
		(unsigned)PS3_OSK_CONTAINER_BYTES);
	ps3_log(message);
#endif
	if (sysMemContainerCreate(&osk_container, PS3_OSK_CONTAINER_BYTES) == 0)
		osk_container_valid = true;
	else
		osk_container_valid = false;
	osk_state = ps3_osk_idle;
}

void PS3_OSK_Shutdown(void)
{
	if (osk_state != ps3_osk_idle)
		oskAbort();
	if (osk_container_valid)
	{
		sysMemContainerDestroy(osk_container);
		osk_container_valid = false;
	}
	osk_state = ps3_osk_idle;
}

boolean PS3_OSK_IsOpen(void)
{
	return osk_state != ps3_osk_idle;
}

boolean PS3_OSK_Open(ps3_osk_mode_t mode, const char *title,
	const char *initial_text, INT32 max_length)
{
	oskParam parameters;
	oskInputFieldInfo input;
	s32 layout_result, initial_result, device_result, dimmer_result, load_result;
	char message[128];

	if (!osk_container_valid || osk_state != ps3_osk_idle)
	{
		snprintf(message, sizeof(message), "[osk] refused: container=%d state=%d",
			(int)osk_container_valid, (int)osk_state);
		ps3_log(message);
		return false;
	}
	if (max_length < 1)
		max_length = 1;
	if (max_length > PS3_OSK_TEXT_MAX - 1)
		max_length = PS3_OSK_TEXT_MAX - 1;

	memset(osk_message, 0, sizeof(osk_message));
	memset(osk_result, 0, sizeof(osk_result));
	memset(&parameters, 0, sizeof(parameters));
	memset(&input, 0, sizeof(input));
	memset(&osk_return, 0, sizeof(osk_return));
	ps3_ascii_to_ucs2(title ? title : "Enter text", osk_message, PS3_OSK_TEXT_MAX);
	ps3_ascii_to_ucs2(initial_text, osk_result, PS3_OSK_TEXT_MAX);

	input.message = osk_message;
	input.startText = osk_result;
	input.maxLength = max_length;
	parameters.allowedPanels = OSK_PANEL_TYPE_ALPHABET
		| OSK_PANEL_TYPE_NUMERAL | OSK_PANEL_TYPE_URL;
	parameters.firstViewPanel = OSK_PANEL_TYPE_ALPHABET;
	parameters.prohibitFlags = OSK_PROHIBIT_RETURN;

	// These are only preferences: a failure here must not stop the OSK from opening.
	layout_result = oskSetKeyLayoutOption(OSK_FULLKEY_PANEL);
	initial_result = oskSetInitialKeyLayout(OSK_INITIAL_FULLKEY_PANEL);
	device_result = oskSetInitialInputDevice(OSK_DEVICE_PAD);
	dimmer_result = oskDisableDimmer();
	load_result = oskLoadAsync(osk_container, &parameters, &input);

	snprintf(message, sizeof(message),
		"[osk] open: layout=%08x initial=%08x device=%08x dimmer=%08x load=%08x",
		(unsigned)layout_result, (unsigned)initial_result, (unsigned)device_result,
		(unsigned)dimmer_result, (unsigned)load_result);
	ps3_log(message);
	if (load_result != 0)
		return false;

	osk_mode = mode;
	osk_state = ps3_osk_opening;
	return true;
}

void PS3_OSK_SysutilCallback(u64 status, u64 param)
{
	(void)param;
	switch (status)
	{
	case SYSUTIL_OSK_LOADED:
		if (osk_state == ps3_osk_opening)
			osk_state = ps3_osk_running;
		break;
	case SYSUTIL_OSK_DONE:
		if (osk_state == ps3_osk_running)
			osk_state = ps3_osk_done;
		break;
	case SYSUTIL_OSK_INPUT_ENTERED:
		break;
	case SYSUTIL_OSK_INPUT_CANCELED:
		if (osk_state == ps3_osk_running)
			osk_state = ps3_osk_done;
		break;
	case SYSUTIL_OSK_UNLOADED:
		if (osk_state == ps3_osk_closing)
		{
			ps3_deliver_result();
			osk_state = ps3_osk_idle;
		}
		break;
	}

	if (osk_state == ps3_osk_done)
	{
		memset(&osk_return, 0, sizeof(osk_return));
		osk_return.str = osk_result;
		osk_return.len = PS3_OSK_TEXT_MAX;
		if (oskUnloadAsync(&osk_return) == 0)
			osk_state = ps3_osk_closing;
		else
			osk_state = ps3_osk_idle;
	}
}
