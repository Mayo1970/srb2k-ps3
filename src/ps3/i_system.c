#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ppu-asm.h>
#include <sys/systime.h>
#include <sysutil/sysutil.h>

#include "../doomdef.h"
#include "../d_main.h"
#include "../d_net.h"
#include "../g_game.h"
#include "../i_sound.h"
#include "../i_system.h"
#include "../i_threads.h"
#include "../i_video.h"
#include "../m_argv.h"
#include "../m_menu.h"
#include "../m_misc.h"
#include "../s_sound.h"
#include "../w_wad.h"
#include "ps3_mem.h"
#include "ps3_platform.h"
#include "ps3_input.h"
#include "ps3_osk.h"
#include "ps3_udplog.h"
#include "ps3_filewriter.h"

extern volatile int ps3_running;
extern event_t events[MAXEVENTS];
extern INT32 eventhead;
extern INT32 eventtail;

UINT8 graphics_started = 0;
UINT8 keyboard_started = 0;

static quitfuncptr quit_functions[MAX_QUIT_FUNCS];
static boolean shutdowning;
static boolean erroring;

precise_t I_GetPreciseTime(void)
{
	return (precise_t)__gettime();
}

UINT64 I_GetPrecisePrecision(void)
{
	return (UINT64)sysGetTimebaseFrequency();
}

void I_Sleep(UINT32 ms)
{
	while (ms)
	{
		UINT32 part = ms > 999 ? 999 : ms;
		usleep(part * 1000);
		ms -= part;
	}
}

void PS3_ProcessSysutil(void)
{
	sysUtilCheckCallback();
	if (!ps3_running)
	{
#ifdef PS3_DEBUG
		ps3_log("trace: sysutil exit request -> I_Quit");
#endif
		I_Quit();
	}
}

void I_StartupTimer(void)
{
}

INT32 I_StartupSystem(void)
{
	double fpscr = 0.0;
	__asm__ __volatile__("mtfsf 255,%0" :: "f"(fpscr));
#ifdef HAVE_THREADS
	I_start_threads();
	I_AddExitFunc(I_stop_threads);
#endif
	return 0;
}

void I_GetEvent(void)
{
#ifdef PS3_DEBUG
	{
		static UINT32 calls = 0;
		char buf[160];

		calls++;
		if (calls <= 3 || calls % 600 == 0)
		{
			snprintf(buf, sizeof buf, "trace: I_GetEvent n=%u", calls);
			ps3_log(buf);
		}
	}
#endif
	PS3_ProcessSysutil();
	PS3_Input_Frame();
}

void I_OsPolling(void)
{
	I_GetEvent();
}

ticcmd_t *I_BaseTiccmd(void)
{
	static ticcmd_t empty;
	return &empty;
}

ticcmd_t *I_BaseTiccmd2(void)
{
	static ticcmd_t empty;
	return &empty;
}

ticcmd_t *I_BaseTiccmd3(void)
{
	static ticcmd_t empty;
	return &empty;
}

ticcmd_t *I_BaseTiccmd4(void)
{
	static ticcmd_t empty;
	return &empty;
}

INT32 I_GetKey(void)
{
	INT32 key = 0;

	for (; eventtail != eventhead; eventtail = (eventtail + 1) & (MAXEVENTS - 1))
	{
		event_t *event = &events[eventtail];
		if (event->type == ev_keydown || event->type == ev_console)
			key = event->data1;
	}
	return key;
}

void I_AddExitFunc(void (*func)(void))
{
	INT32 i;
	for (i = 0; i < MAX_QUIT_FUNCS; i++)
		if (!quit_functions[i])
		{
			quit_functions[i] = func;
			return;
		}
}

void I_RemoveExitFunc(void (*func)(void))
{
	INT32 i;
	for (i = 0; i < MAX_QUIT_FUNCS; i++)
		if (quit_functions[i] == func)
		{
			for (; i < MAX_QUIT_FUNCS - 1; i++)
				quit_functions[i] = quit_functions[i + 1];
			quit_functions[MAX_QUIT_FUNCS - 1] = NULL;
			return;
		}
}

void I_ShutdownSystem(void)
{
	INT32 i;
	PS3_OSK_Shutdown();
	PS3_Input_Shutdown();
	for (i = MAX_QUIT_FUNCS - 1; i >= 0; i--)
		if (quit_functions[i])
		{
			quitfuncptr func = quit_functions[i];
			quit_functions[i] = NULL;
			func();
		}
#ifdef LOGMESSAGES
	if (logstream)
	{
		I_OutputMsg("I_ShutdownSystem(): end of logstream.\n");
		fclose(logstream);
		logstream = NULL;
	}
#endif
}

void I_OutputMsg(const char *format, ...)
{
	char message[8192];
	va_list args;
	va_start(args, format);
	vsnprintf(message, sizeof message, format, args);
	va_end(args);
	fputs(message, stdout);
	fflush(stdout);
#if defined(PS3_DEBUG) || defined(PS3_PROFILE)
	PS3_UDPLog_Send(message);
#endif
#ifdef LOGMESSAGES
	if (logstream)
	{
		fputs(message, logstream);
		fflush(logstream);
	}
#endif
}

const char *PS3_CACertPath(int report_if_missing)
{
	static char path[160];
	static boolean missing_reported;
	FILE *file;
	snprintf(path, sizeof path, "%s/cacert.pem", ps3_data_root);
	file = fopen(path, "rb");
	if (file)
		fclose(file);
	else if (report_if_missing && !missing_reported)
	{
		I_OutputMsg("PS3 HTTPS unavailable: place the Mozilla CA bundle at %s\n", path);
		missing_reported = true;
	}
	return path;
}

static void save_game_state(void)
{
	M_SaveConfig(NULL);
#ifndef NONET
	D_SaveBan();
#endif
	G_SaveGameData(false);
	if (demo.recording)
		G_CheckDemoStatus();
	if (metalrecording)
		G_StopMetalRecording();
}

static void shutdown_game(void)
{
	if (shutdowning)
		return;
	shutdowning = true;
	D_QuitNetGame();
	I_ShutdownMusic();
	I_ShutdownSound();
	I_ShutdownCD();
	I_ShutdownGraphics();
	I_ShutdownSystem();
	W_Shutdown();
}

void I_Quit(void)
{
	PS3_FileWriter_Flush();
	if (!shutdowning)
	{
		save_game_state();
		shutdown_game();
	}
	exit(0);
}

void I_Error(const char *format, ...)
{
	char message[8192];
	char path[160];
	va_list args;
	FILE *file;

	va_start(args, format);
	vsnprintf(message, sizeof message, format, args);
	va_end(args);
	I_OutputMsg("\nI_Error(): %s\n", message);
	ps3_log(message);
	PS3_FileWriter_Flush();
	snprintf(path, sizeof path, "%s/error.txt", ps3_data_root);
	file = fopen(path, "w");
	if (file)
	{
		fprintf(file, "%s\n", message);
		fclose(file);
	}
	if (shutdowning)
		exit(1);
	if (erroring)
		exit(1);
	erroring = true;
	save_game_state();
	shutdown_game();
	exit(1);
}

UINT32 I_GetFreeMem(UINT32 *total)
{
	uint64_t probe = ps3_mem_get_probe_bytes();
	uint64_t available = ps3_mem_get_available_bytes();
	if (total)
		*total = probe > UINT32_MAX ? UINT32_MAX : (UINT32)probe;
	return available > UINT32_MAX ? UINT32_MAX : (UINT32)available;
}

void I_GetDiskFreeSpace(INT64 *freespace)
{
	*freespace = ((INT64)1 << 60);
}

char *I_GetUserName(void)
{
	static char username[SYSUTIL_SYSTEMPARAM_NICKNAME_SIZE];
	static char fallback[] = "player";
	static int initialized;
	int result;

	if (!initialized)
	{
		initialized = 1;
		username[0] = '\0';
		result = sysUtilGetSystemParamString(
			SYSUTIL_SYSTEMPARAM_ID_CURRENT_USERNAME,
			username, SYSUTIL_SYSTEMPARAM_CURRENT_USERNAME_SIZE);
		username[SYSUTIL_SYSTEMPARAM_CURRENT_USERNAME_SIZE - 1] = '\0';
		if (result != 0 || !username[0])
		{
			username[0] = '\0';
			result = sysUtilGetSystemParamString(
				SYSUTIL_SYSTEMPARAM_ID_NICKNAME,
				username, SYSUTIL_SYSTEMPARAM_NICKNAME_SIZE);
			username[SYSUTIL_SYSTEMPARAM_NICKNAME_SIZE - 1] = '\0';
			if (result != 0)
				username[0] = '\0';
		}
	}
	return username[0] ? username : fallback;
}

INT32 I_mkdir(const char *dirname, INT32 unixright)
{
	struct stat info;
	if (mkdir(dirname, (mode_t)unixright) == 0)
		return 0;
	if ((errno == EEXIST || errno == EACCES)
		&& stat(dirname, &info) == 0 && S_ISDIR(info.st_mode))
		return 0;
	return -1;
}

const CPUInfoFlags *I_CPUInfo(void)
{
	static CPUInfoFlags info;
	memset(&info, 0, sizeof info);
	return &info;
}

const char *I_LocateWad(void)
{
	return ps3_data_root;
}

char *I_GetEnv(const char *name)
{
	return getenv(name);
}

INT32 I_PutEnv(char *variable)
{
	return putenv(variable);
}

INT32 I_ClipboardCopy(const char *data, size_t size)
{
	(void)data;
	(void)size;
	return -1;
}

const char *I_ClipboardPaste(void)
{
	return NULL;
}

void I_RegisterSysCommands(void)
{
}

#ifndef NOMUMBLE
void I_UpdateMumble(const mobj_t *mobj, const listener_t listener)
{
	(void)mobj;
	(void)listener;
}
#endif
