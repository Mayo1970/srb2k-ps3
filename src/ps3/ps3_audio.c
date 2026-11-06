#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <altivec.h>

#include <ppu-types.h>
#include <audio/audio.h>
#include <sys/event_queue.h>
#include <sys/sem.h>
#include <sys/thread.h>
#include <sysmodule/sysmodule.h>

#include "ps3_audio.h"

void I_OutputMsg(const char *error, ...);

#define PS3_AUDIO_CHANNELS 2
#define PS3_AUDIO_PORT_BLOCKS AUDIO_BLOCK_8
#define PS3_AUDIO_RING_BLOCKS 16
#define PS3_AUDIO_KEEP_AHEAD 4
#define PS3_AUDIO_PORT_STACK 0x4000
#define PS3_AUDIO_MIXER_STACK 0x40000
#define PS3_AUDIO_PORT_PRIORITY 100
#define PS3_AUDIO_MIXER_PRIORITY 500
#define PS3_AUDIO_ALREADY_LOADED 0x8001112e

static audioPortConfig audio_config;
static u32 audio_port;
static sys_event_queue_t audio_queue;
static sys_ipc_key_t audio_queue_key;
static sys_sem_t mixer_semaphore;
static sys_ppu_thread_t port_thread;
static sys_ppu_thread_t mixer_thread;
static UINT8 module_loaded;
static UINT8 audio_initialized;
static UINT8 port_opened;
static UINT8 queue_created;
static UINT8 queue_attached;
static UINT8 semaphore_created;
static UINT8 port_thread_created;
static UINT8 mixer_thread_created;
static UINT8 port_started;
static volatile UINT8 audio_running;
static volatile UINT32 ring_read;
static volatile UINT32 ring_write;
static void (*audio_mix_block)(INT16 *stereo, UINT32 frames);
static INT16 audio_ring[PS3_AUDIO_RING_BLOCKS][PS3_AUDIO_BLOCK_FRAMES * PS3_AUDIO_CHANNELS] __attribute__((aligned(16)));
static float audio_staging[PS3_AUDIO_BLOCK_FRAMES * PS3_AUDIO_CHANNELS] __attribute__((aligned(16)));

static void audio_fill_ring(void)
{
	UINT32 write = ring_write;
	UINT32 read = ring_read;
	if (write - read >= PS3_AUDIO_KEEP_AHEAD || !audio_mix_block)
		return;
	audio_mix_block(audio_ring[write % PS3_AUDIO_RING_BLOCKS], PS3_AUDIO_BLOCK_FRAMES);
	__sync_synchronize();
	ring_write = write + 1;
}

static void audio_port_worker(void *argument)
{
	volatile UINT64 *read_index;
	float *data_start;
	UINT64 block_count;
	(void)argument;
	read_index = (volatile UINT64 *)(uintptr_t)audio_config.readIndex;
	data_start = (float *)(uintptr_t)audio_config.audioDataStart;
	block_count = audio_config.numBlocks;
	if (!read_index || !data_start || !block_count)
		goto done;

	while (audio_running)
	{
		sys_event_t event;
		UINT32 i;
		UINT64 current_block;
		UINT32 write_block;
		float *destination;
		UINT32 read;
		UINT32 write;
		const INT16 *source = NULL;
		if (sysEventQueueReceive(audio_queue, &event, 20000) != 0)
			continue;
		if (!audio_running)
			break;

		current_block = *read_index;
		write_block = (UINT32)((current_block + 1) % block_count);
		destination = data_start + write_block * PS3_AUDIO_BLOCK_FRAMES * PS3_AUDIO_CHANNELS;
		read = ring_read;
		__sync_synchronize();
		write = ring_write;
		if (read != write)
		{
			source = audio_ring[read % PS3_AUDIO_RING_BLOCKS];
			for (i = 0; i < PS3_AUDIO_BLOCK_FRAMES * PS3_AUDIO_CHANNELS / 8; i++)
			{
				vector signed short samples = vec_ld(0, (const vector signed short *)(source + i * 8));
				vector signed int high = vec_unpackh(samples);
				vector signed int low = vec_unpackl(samples);
				vector float scale = vec_splats(1.0f / 32768.0f);
				vector float zero = vec_splats(0.0f);
				vec_st(vec_madd(vec_ctf(high, 0), scale, zero), 0, audio_staging + i * 8);
				vec_st(vec_madd(vec_ctf(low, 0), scale, zero), 16, audio_staging + i * 8);
			}
			memcpy(destination, audio_staging, sizeof(audio_staging));
			__sync_synchronize();
			ring_read = read + 1;
		}
		else
			memset(destination, 0, sizeof(audio_staging));

		sysSemPost(mixer_semaphore, 1);
	}

done:
	sysThreadExit(0);
}

static void audio_mixer_worker(void *argument)
{
	(void)argument;
	while (audio_running)
	{
		if (sysSemWait(mixer_semaphore, 20000) != 0)
			continue;
		while (audio_running)
		{
			UINT32 read = ring_read;
			UINT32 write = ring_write;
			__sync_synchronize();
			if (write - read >= PS3_AUDIO_KEEP_AHEAD)
				break;
			audio_fill_ring();
		}
	}
	sysThreadExit(0);
}

static void audio_join_workers(void)
{
	UINT64 result;
	if (!port_thread_created && !mixer_thread_created)
		return;
	audio_running = 0;
	if (semaphore_created)
		sysSemPost(mixer_semaphore, 1);
	if (port_thread_created)
	{
		sysThreadJoin(port_thread, &result);
		port_thread_created = 0;
	}
	if (mixer_thread_created)
	{
		sysThreadJoin(mixer_thread, &result);
		mixer_thread_created = 0;
	}
}

void PS3_Audio_Shutdown(void)
{
	audio_running = 0;
	if (port_started)
	{
		audioPortStop(audio_port);
		port_started = 0;
	}
	audio_join_workers();
	if (semaphore_created)
	{
		sysSemDestroy(mixer_semaphore);
		semaphore_created = 0;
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
	audio_mix_block = NULL;
}

static boolean audio_fail(const char *step, s32 code)
{
	I_OutputMsg("PS3_Audio_Init: %s failed: 0x%08x\n", step, (unsigned)code);
	PS3_Audio_Shutdown();
	return false;
}

boolean PS3_Audio_Init(void (*mix_block)(INT16 *stereo, UINT32 frames))
{
	audioPortParam parameters;
	sys_sem_attr_t semaphore_attributes;
	s32 result;

	PS3_Audio_Shutdown();
	audio_mix_block = mix_block;
	ring_read = ring_write = 0;
	memset(&audio_config, 0, sizeof(audio_config));
	memset(audio_ring, 0, sizeof(audio_ring));
	if (!audio_mix_block)
		return false;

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

	memset(&semaphore_attributes, 0, sizeof(semaphore_attributes));
	semaphore_attributes.attr_protocol = SYS_SEM_ATTR_PROTOCOL;
	semaphore_attributes.attr_pshared = SYS_SEM_ATTR_PSHARED;
	memcpy(semaphore_attributes.name, "kartmix", 7);
	result = sysSemCreate(&mixer_semaphore, &semaphore_attributes, 0, PS3_AUDIO_RING_BLOCKS);
	if (result != 0)
		return audio_fail("sysSemCreate", result);
	semaphore_created = 1;

	audio_running = 1;
	for (result = 0; result < PS3_AUDIO_KEEP_AHEAD; result++)
		audio_fill_ring();
	{
		static char port_name[] = "kartport";
		result = sysThreadCreate(&port_thread, audio_port_worker, 0, PS3_AUDIO_PORT_PRIORITY,
			PS3_AUDIO_PORT_STACK, THREAD_JOINABLE, port_name);
		if (result != 0)
			return audio_fail("sysThreadCreate(port)", result);
		port_thread_created = 1;
	}
	{
		static char mixer_name[] = "kartmix";
		result = sysThreadCreate(&mixer_thread, audio_mixer_worker, 0, PS3_AUDIO_MIXER_PRIORITY,
			PS3_AUDIO_MIXER_STACK, THREAD_JOINABLE, mixer_name);
		if (result != 0)
			return audio_fail("sysThreadCreate(mixer)", result);
		mixer_thread_created = 1;
	}
	result = audioPortStart(audio_port);
	if (result != 0)
		return audio_fail("audioPortStart", result);
	port_started = 1;
	return true;
}
