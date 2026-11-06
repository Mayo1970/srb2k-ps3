#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <ppu-types.h>
#include <audio/audio.h>
#include <sys/event_queue.h>
#include <sys/spu.h>
#include <sys/thread.h>
#include <lv2/spu.h>
#include <sysmodule/sysmodule.h>
#include <unistd.h>

#include "ps3_audio.h"

void I_OutputMsg(const char *error, ...);

extern const u8 spu_mix_elf[];

#define PS3_AUDIO_CHANNELS 2
#define PS3_AUDIO_PORT_BLOCKS AUDIO_BLOCK_8
#define PS3_AUDIO_PORT_STACK 0x4000
#define PS3_AUDIO_PORT_PRIORITY 100
#define PS3_AUDIO_ALREADY_LOADED 0x8001112e
#define PS3_AUDIO_SPU_INIT_COUNT 6
#define PS3_AUDIO_SPU_GROUP_PRIORITY 100
#define PS3_AUDIO_QUIT_POLLS 200
#define PS3_LWSYNC() __asm__ volatile("lwsync" ::: "memory")

static spumix_ctrl_t ctrl __attribute__((aligned(128)));
static spumix_status_t status __attribute__((aligned(128)));
static spumix_cmd_t cmds[SPUMIX_CMD_COUNT] __attribute__((aligned(128)));
static float out[SPUMIX_OUT_BLOCKS][SPUMIX_BLOCK_FRAMES * 2] __attribute__((aligned(128)));
static INT16 music[SPUMIX_MUSIC_FRAMES * 2] __attribute__((aligned(128)));

static audioPortConfig audio_config;
static u32 audio_port;
static sys_event_queue_t audio_queue;
static sys_ipc_key_t audio_queue_key;
static sys_ppu_thread_t port_thread;
static sys_spu_group_t spu_group;
static sys_spu_thread_t spu_thread;
static UINT8 module_loaded;
static UINT8 audio_initialized;
static UINT8 port_opened;
static UINT8 queue_created;
static UINT8 queue_attached;
static UINT8 port_thread_created;
static UINT8 port_started;
static UINT8 spu_group_created;
static UINT8 spu_started;
static volatile UINT8 audio_running;

static void audio_port_worker(void *argument)
{
	volatile UINT64 *read_index;
	float *data_start;
	UINT64 block_count;
	volatile spumix_ctrl_t *control = &ctrl;
	volatile const spumix_status_t *state = &status;
	(void)argument;
	read_index = (volatile UINT64 *)(uintptr_t)audio_config.readIndex;
	data_start = (float *)(uintptr_t)audio_config.audioDataStart;
	block_count = audio_config.numBlocks;
	if (!read_index || !data_start || !block_count)
		goto done;

	while (audio_running)
	{
		sys_event_t event;
		UINT64 current_block;
		UINT32 write_block;
		float *destination;
		UINT32 read;
		UINT32 write;
		if (sysEventQueueReceive(audio_queue, &event, 20000) != 0)
			continue;
		if (!audio_running)
			break;

		current_block = *read_index;
		write_block = (UINT32)((current_block + 1) % block_count);
		destination = data_start + write_block * SPUMIX_BLOCK_FRAMES * PS3_AUDIO_CHANNELS;
		read = control->out_read;
		write = state->out_write;
		if (write != read && write - read <= SPUMIX_OUT_BLOCKS)
		{
			PS3_LWSYNC();
			memcpy(destination, out[read & (SPUMIX_OUT_BLOCKS - 1)], SPUMIX_BLOCK_BYTES);
			PS3_LWSYNC();
			control->out_read = read + 1;
		}
		else
			memset(destination, 0, SPUMIX_BLOCK_BYTES);
	}

done:
	sysThreadExit(0);
}

void PS3_Audio_Shutdown(void)
{
	u64 result;
	u32 cause;
	u32 spu_status;
	UINT32 polls;
	volatile spumix_ctrl_t *control = &ctrl;
	volatile const spumix_status_t *state = &status;

	audio_running = 0;
	if (port_started)
	{
		audioPortStop(audio_port);
		port_started = 0;
	}
	if (port_thread_created)
	{
		sysThreadJoin(port_thread, &result);
		port_thread_created = 0;
	}
	if (spu_group_created)
	{
		if (spu_started)
		{
			PS3_LWSYNC();
			control->quit = 1;
			for (polls = 0; polls < PS3_AUDIO_QUIT_POLLS && !state->quit_ack; polls++)
				usleep(1000);
			if (!state->quit_ack)
				sysSpuThreadGroupTerminate(spu_group, 0);
			sysSpuThreadGroupJoin(spu_group, &cause, &spu_status);
			spu_started = 0;
		}
		sysSpuThreadGroupDestroy(spu_group);
		spu_group_created = 0;
	}
	if (queue_attached)
	{
		audioRemoveNotifyEventQueue(audio_queue_key);
		queue_attached = 0;
	}
	if (queue_created)
	{
		sysEventQueueDestroy(audio_queue, 0);
		queue_created = 0;
	}
	if (port_opened)
	{
		audioPortClose(audio_port);
		port_opened = 0;
	}
	if (audio_initialized)
	{
		audioQuit();
		audio_initialized = 0;
	}
	if (module_loaded)
	{
		sysModuleUnload(SYSMODULE_AUDIO);
		module_loaded = 0;
	}
}

static boolean audio_fail(const char *step, s32 code)
{
	I_OutputMsg("PS3_Audio_Init: %s failed: 0x%08x\n", step, (unsigned)code);
	PS3_Audio_Shutdown();
	return false;
}

static s32 audio_spu_start(sysSpuImage *image, const char **step)
{
	sysSpuThreadGroupAttribute group_attributes;
	sysSpuThreadAttribute thread_attributes;
	sysSpuThreadArgument arguments;
	s32 result;

	sysSpuThreadGroupAttributeInitialize(group_attributes);
	sysSpuThreadGroupAttributeName(group_attributes, "kartmix");
	*step = "sysSpuThreadGroupCreate";
	result = sysSpuThreadGroupCreate(&spu_group, 1, PS3_AUDIO_SPU_GROUP_PRIORITY, &group_attributes);
	if (result != 0)
		return result;
	spu_group_created = 1;

	sysSpuThreadAttributeInitialize(thread_attributes);
	sysSpuThreadAttributeName(thread_attributes, "kartmix");
	sysSpuThreadArgumentInitialize(arguments);
	arguments.arg0 = (u64)(uintptr_t)&ctrl;
	*step = "sysSpuThreadInitialize";
	result = sysSpuThreadInitialize(&spu_thread, spu_group, 0, image, &thread_attributes, &arguments);
	if (result != 0)
		return result;

	*step = "sysSpuThreadGroupStart";
	result = sysSpuThreadGroupStart(spu_group);
	if (result != 0)
		return result;
	spu_started = 1;
	return 0;
}

boolean PS3_Audio_Init(void)
{
	audioPortParam parameters;
	sysSpuImage spu_image;
	const char *step = "";
	s32 result;

	PS3_Audio_Shutdown();
	memset(&ctrl, 0, sizeof(ctrl));
	memset(&status, 0, sizeof(status));
	memset(cmds, 0, sizeof(cmds));
	memset(out, 0, sizeof(out));
	memset(music, 0, sizeof(music));
	ctrl.cmd_ea = (uint64_t)(uintptr_t)cmds;
	ctrl.out_ea = (uint64_t)(uintptr_t)out;
	ctrl.music_ea = (uint64_t)(uintptr_t)music;
	ctrl.status_ea = (uint64_t)(uintptr_t)&status;

	result = sysModuleLoad(SYSMODULE_AUDIO);
	if (result != 0 && (UINT32)result != PS3_AUDIO_ALREADY_LOADED)
		return audio_fail("sysModuleLoad", result);
	module_loaded = (result == 0);
	result = audioInit();
	if (result != 0)
		return audio_fail("audioInit", result);
	audio_initialized = 1;

	memset(&parameters, 0, sizeof(parameters));
	parameters.numChannels = AUDIO_PORT_2CH;
	parameters.numBlocks = PS3_AUDIO_PORT_BLOCKS;
	parameters.attrib = AUDIO_PORT_INITLEVEL;
	parameters.level = 1.0f;
	result = audioPortOpen(&parameters, &audio_port);
	if (result != 0)
		return audio_fail("audioPortOpen", result);
	port_opened = 1;
	result = audioGetPortConfig(audio_port, &audio_config);
	if (result != 0)
		return audio_fail("audioGetPortConfig", result);
	if (!audio_config.readIndex || !audio_config.audioDataStart || !audio_config.numBlocks)
		return audio_fail("audioPortConfig fields", 0);
	result = audioCreateNotifyEventQueue(&audio_queue, &audio_queue_key);
	if (result != 0)
		return audio_fail("audioCreateNotifyEventQueue", result);
	queue_created = 1;
	result = audioSetNotifyEventQueue(audio_queue_key);
	if (result != 0)
		return audio_fail("audioSetNotifyEventQueue", result);
	queue_attached = 1;
	sysEventQueueDrain(audio_queue);

	result = sysSpuInitialize(PS3_AUDIO_SPU_INIT_COUNT, 0);
	if (result != 0)
		I_OutputMsg("PS3_Audio_Init: sysSpuInitialize returned 0x%08x, continuing\n", (unsigned)result);
	result = sysSpuImageImport(&spu_image, spu_mix_elf, 0);
	if (result != 0)
		return audio_fail("sysSpuImageImport", result);
	result = audio_spu_start(&spu_image, &step);
	sysSpuImageClose(&spu_image);
	if (result != 0)
		return audio_fail(step, result);

	audio_running = 1;
	{
		static char port_name[] = "kartport";
		result = sysThreadCreate(&port_thread, audio_port_worker, 0, PS3_AUDIO_PORT_PRIORITY,
			PS3_AUDIO_PORT_STACK, THREAD_JOINABLE, port_name);
		if (result != 0)
			return audio_fail("sysThreadCreate(port)", result);
		port_thread_created = 1;
	}
	result = audioPortStart(audio_port);
	if (result != 0)
		return audio_fail("audioPortStart", result);
	port_started = 1;
	return true;
}

volatile spumix_ctrl_t *PS3_Audio_Ctrl(void)
{
	return &ctrl;
}

volatile const spumix_status_t *PS3_Audio_Status(void)
{
	return &status;
}

spumix_cmd_t *PS3_Audio_Cmds(void)
{
	return cmds;
}

INT16 *PS3_Audio_MusicFifo(void)
{
	return music;
}
