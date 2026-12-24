#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/process.h>
#include <sysutil/sysutil.h>

#include "../d_main.h"
#include "../i_system.h"
#include "../m_argv.h"
#include "ps3_addons.h"
#include "ps3_mem.h"
#include "ps3_input.h"
#include "ps3_osk.h"
#include "ps3_platform.h"
#include "ps3_rsx.h"
#include "ps3_udplog.h"
#include "ps3_filewriter.h"

SYS_PROCESS_PARAM(1001, 0x100000);

char ps3_data_root[128] = "/dev_hdd0/data/srb2kart";
volatile int ps3_running = 1;

#ifdef LOGMESSAGES
FILE *logstream = NULL;
#endif

static void ps3_sysutil_callback(uint64_t status, uint64_t param, void *userdata)
{
	(void)param;
	(void)userdata;
	PS3_OSK_SysutilCallback(status, param);
	if (status == SYSUTIL_EXIT_GAME)
		ps3_running = 0;
}

#ifdef PS3_DEBUG
void ps3_log(const char *message)
{
	char path[160];
	char line[1024];
	FILE *file;
	snprintf(path, sizeof path, "%s/log_ps3.txt", ps3_data_root);
	file = fopen(path, "a");
	if (file)
	{
		fprintf(file, "%s\n", message);
		fclose(file);
	}
	snprintf(line, sizeof line, "%s\n", message);
	PS3_UDPLog_Send(line);
}
#endif

static int ps3_setup_filesystem(void)
{
	static const char *const roots[] = {
		"/dev_hdd0/data/srb2kart",
		"/dev_usb000/srb2kart",
		"/dev_usb001/srb2kart",
		"/dev_usb002/srb2kart",
		"/dev_usb003/srb2kart",
		"/dev_usb004/srb2kart",
		"/dev_usb005/srb2kart",
		"/dev_usb006/srb2kart"
	};
	size_t i;

	for (i = 0; i < sizeof roots / sizeof roots[0]; i++)
	{
		char path[160];
		FILE *file;

		snprintf(path, sizeof path, "%s/srb2.srb", roots[i]);
		file = fopen(path, "rb");
		if (!file)
			continue;
		fclose(file);
		if (chdir(roots[i]) != 0)
			continue;
		snprintf(ps3_data_root, sizeof ps3_data_root, "%s", roots[i]);
		return 1;
	}

	return 0;
}

int main(int argc, char **argv)
{
	PS3_SetMainThread();
	myargc = argc;
	myargv = argv;
	sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, ps3_sysutil_callback, NULL);
	PS3_UDPLog_Init();
	PS3_UDPLog_Send("boot: udplog up\n");

	printf("SRB2Kart PS3 starting...\n");
	if (!ps3_setup_filesystem())
	{
		printf("FATAL: srb2.srb was not found on HDD or USB.\n");
		ps3_log("FATAL: could not find srb2.srb on HDD or USB");
		while (ps3_running)
			sysUtilCheckCallback();
		return 1;
	}

#ifdef PS3_DEBUG
	{
		char path[160];
		FILE *file;
		snprintf(path, sizeof path, "%s/log_ps3.txt", ps3_data_root);
		file = fopen(path, "w");
		if (file)
			fclose(file);
	}
#endif

	ps3_log("boot: data root ready");
	PS3_Input_Init();
	PS3_OSK_Init();
	PS3_RSX_Init();
	ps3_mem_init();
	PS3_FileWriter_Init();

#if defined(LOGMESSAGES) && defined(PS3_DEBUG)
	{
		char path[160];
		snprintf(path, sizeof path, "%s/log.txt", ps3_data_root);
		logstream = fopen(path, "w");
	}
#endif

	I_StartupSystem();
	ps3_log("boot: system startup complete");
	D_SRB2Main();
	PS3_Addons_BootDone();
#ifdef PS3_DEBUG
	ps3_log("trace: D_SRB2Loop");
#endif
	D_SRB2Loop();
	return 0;
}
