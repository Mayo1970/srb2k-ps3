#include <limits.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ppu-types.h>
#include <sys/thread.h>
#include <vorbis/vorbisfile.h>

#include "../doomdef.h"
#include "../byteptr.h"
#include "../i_sound.h"
#include "../i_system.h"
#include "../i_threads.h"
#include "../m_swap.h"
#include "../s_sound.h"
#include "../sounds.h"
#include "../w_wad.h"
#include "../z_zone.h"
#include "ps3_audio.h"
#include "ps3_mem.h"
#include "ps3_perf.h"

#define PS3_SFX_CHANNELS SPUMIX_VOICES
#define PS3_SFX_JOBS 64
#define PS3_SFX_READY 0
#define PS3_SFX_PENDING 1
#define PS3_SFX_FAILED 2
#define PS3_JOB_FREE 0
#define PS3_JOB_QUEUED 1
#define PS3_JOB_DONE_OK 2
#define PS3_JOB_DONE_FAIL 3
#define PS3_MUSIC_SOURCE_FRAMES 8192
#define PS3_MUSIC_DECODE_FRAMES 4096
#define PS3_MUSIC_OUTPUT_FRAMES 1024
#define PS3_MUSIC_RATE_LIMIT 384000
#define PS3_DECODE_PRIORITY 900
#define PS3_DECODE_STACK 0x40000
#define PS3_DECODE_IDLE_US 5000
#define PS3_SFX_WAIT_US 100
#define PS3_SFX_WAIT_POLLS 1000
#define PS3_JOB_PATH 256
#define PS3_LWSYNC() __asm__ volatile("lwsync" ::: "memory")

typedef struct ps3_sfx_s
{
	UINT32 rate;
	UINT32 frames;
	UINT8 channels;
	UINT8 state;        // PS3_SFX_READY, PS3_SFX_PENDING, PS3_SFX_FAILED
	UINT8 heap_samples; // samples came from malloc (async decode), not from this zone block
	INT16 *samples;
	struct ps3_sfx_job_s *job; // non-NULL while PENDING
} ps3_sfx_t;

typedef struct ps3_wave_s
{
	const UINT8 *samples;
	UINT32 rate;
	UINT32 frames;
	UINT16 channels;
	UINT16 bits;
	UINT16 block_align;
} ps3_wave_t;

// Decode job for one sound; from_file jobs read their own file, others decode the private copy in lump.
typedef struct ps3_sfx_job_s
{
	ps3_sfx_t *sfx;          // NULL once the sfx was freed (orphan)
	UINT8 *lump;             // malloc copy of the compressed lump, freed by the main thread when the job is retired
	size_t length;
	char path[PS3_JOB_PATH]; // from_file: file holding the lump
	unsigned long position;  // from_file: lump offset in path
	size_t size;             // from_file: lump size in bytes
	UINT8 from_file;
	char name[9];            // sound name for the unsupported-format message
	INT16 *samples;          // result (malloc), owned by the job until retired
	UINT32 frames, rate;
	UINT8 channels;
	size_t charged;          // bytes charged with ps3_mem_charge_external
	volatile UINT8 state;    // FREE, QUEUED, DONE_OK, DONE_FAIL
} ps3_sfx_job_t;

// PPE-side view of one SPU voice: the sample being played and the start seq.
typedef struct ps3_voice_s
{
	ps3_sfx_t *sfx;
	UINT16 seq;
	UINT8 requested;
	UINT8 pending;      // waiting for an async decode; START is pushed when it is ready
	INT32 left_gain;
	INT32 right_gain;
} ps3_voice_t;

typedef struct ps3_memory_stream_s
{
	const UINT8 *data;
	size_t length;
	size_t position;
} ps3_memory_stream_t;

typedef struct ps3_music_buf_s
{
	UINT8 *data;            // malloc'd song bytes, owned by the active slot or the cache
	size_t size;
	char path[PS3_JOB_PATH];
	unsigned long position;
	UINT32 stamp;          // LRU clock value while the buffer is cached
} ps3_music_buf_t;

typedef struct ps3_music_req_s
{
	char path[PS3_JOB_PATH];
	unsigned long position;
	size_t size;
	UINT32 id;
} ps3_music_req_t;

static I_mutex decoder_mutex;
UINT8 sound_started = false;
static ps3_voice_t voices[PS3_SFX_CHANNELS];
static UINT8 sfx_volume;
static UINT8 music_volume;
static UINT8 ppe_internal_volume = 100;
static UINT8 music_loaded;
static volatile UINT8 music_playing;
static volatile UINT8 song_paused;
static UINT8 music_looping;
static UINT8 music_decoder_open;
static UINT8 music_fifo_eof;
static UINT8 music_source_eof;
static UINT8 music_source_channels;
static UINT32 music_source_rate;
static UINT32 music_source_count;
static UINT32 music_source_position;
static UINT32 music_source_fraction;
static UINT32 music_source_step;
static UINT32 music_loop_point_ms;
static ogg_int64_t music_loop_sample;
static OggVorbis_File music_decoders[2];
static ps3_memory_stream_t music_streams[2];
static OggVorbis_File *music_dec = &music_decoders[0];
static ps3_memory_stream_t *music_str = &music_streams[0];
static UINT8 music_active;
static ps3_music_buf_t music_active_buf;
static ps3_music_buf_t music_cache[2];
static UINT32 music_cache_clock;
static ps3_music_req_t music_request;
static UINT8 music_request_pending;
static UINT8 music_loading;
static UINT32 music_request_id;
static UINT8 music_pending_play;
static UINT8 music_pending_looping;
static UINT32 music_pending_position_ms;
static UINT8 music_pending_loop_set;
static UINT32 music_pending_loop_ms;
static UINT8 music_seek_pending;
static UINT32 music_seek_ms;
static INT16 music_source_buffer[PS3_MUSIC_SOURCE_FRAMES * 2];
static INT16 music_decode_buffer[PS3_MUSIC_DECODE_FRAMES * 2];
static INT16 music_output_buffer[PS3_MUSIC_OUTPUT_FRAMES * 2];
static UINT32 music_write;
static UINT32 music_gen;
static UINT32 music_start_ms;
static INT32 music_error_code;
static UINT8 music_error_pending;
static UINT32 fade_id;
static UINT8 fade_waiting;
static UINT8 fade_running;
static void (*fade_callback)(void);
static ps3_sfx_job_t sfx_jobs[PS3_SFX_JOBS];
// Single producer (main thread) and single consumer (decode thread) of job indices.
static volatile UINT32 sfx_queue[PS3_SFX_JOBS];
static volatile UINT32 sfx_queue_head;
static volatile UINT32 sfx_queue_tail;
static volatile UINT8 decode_running;
static sys_ppu_thread_t decode_thread;
static UINT8 decode_thread_created;
static FILE *decode_file;
static char decode_file_path[PS3_JOB_PATH];
static UINT8 unknown_sfx_logged;
static UINT8 unsupported_music_logged;
static UINT8 cmd_full_logged;
static UINT8 sfx_wait_logged;

static size_t PS3_MemoryRead(void *destination, size_t size, size_t count, void *source)
{
	ps3_memory_stream_t *stream = source;
	size_t bytes;
	if (!size || count > SIZE_MAX / size)
		return 0;
	bytes = size * count;
	if (bytes > stream->length - stream->position)
		bytes = stream->length - stream->position;
	bytes -= bytes % size;
	memcpy(destination, stream->data + stream->position, bytes);
	stream->position += bytes;
	return bytes / size;
}

static int PS3_MemorySeek(void *source, ogg_int64_t offset, int whence)
{
	ps3_memory_stream_t *stream = source;
	ogg_int64_t base;
	ogg_int64_t target;
	switch (whence)
	{
	case SEEK_SET: base = 0; break;
	case SEEK_CUR: base = (ogg_int64_t)stream->position; break;
	case SEEK_END: base = (ogg_int64_t)stream->length; break;
	default: return -1;
	}
	target = base + offset;
	if (target < 0 || (UINT64)target > stream->length)
		return -1;
	stream->position = (size_t)target;
	return 0;
}

static int PS3_MemoryClose(void *source)
{
	(void)source;
	return 0;
}

static long PS3_MemoryTell(void *source)
{
	ps3_memory_stream_t *stream = source;
	if (stream->position > LONG_MAX)
		return -1;
	return (long)stream->position;
}

static const ov_callbacks ps3_ogg_callbacks = {
	PS3_MemoryRead,
	PS3_MemorySeek,
	PS3_MemoryClose,
	PS3_MemoryTell
};

static UINT16 PS3_ReadLE16(const UINT8 *data)
{
	UINT16 value;
	memcpy(&value, data, sizeof(value));
	return (UINT16)SHORT(value);
}

static UINT32 PS3_ReadLE32(const UINT8 *data)
{
	UINT32 value;
	memcpy(&value, data, sizeof(value));
	return (UINT32)LONG(value);
}

static size_t PS3_SfxBytes(const ps3_sfx_t *sfx)
{
	return (size_t)sfx->frames * sfx->channels * sizeof(INT16);
}

static boolean PS3_FormatOk(UINT32 rate, UINT32 frames, UINT8 channels)
{
	return rate && rate <= PS3_MUSIC_RATE_LIMIT && frames && (channels == 1 || channels == 2);
}

// Samples are 16-byte aligned for SPU DMA; the 15 extra bytes pay for that padding.
static ps3_sfx_t *PS3_AllocSfx(UINT32 rate, UINT32 frames, UINT8 channels)
{
	size_t samples;
	size_t bytes;
	ps3_sfx_t *sfx;
	if (!PS3_FormatOk(rate, frames, channels))
		return NULL;
	if ((size_t)frames > (SIZE_MAX - sizeof(*sfx) - 15) / (channels * sizeof(INT16)))
		return NULL;
	samples = (size_t)frames * channels;
	bytes = sizeof(*sfx) + 15 + samples * sizeof(INT16);
	sfx = Z_Malloc(bytes, PU_SOUND, NULL);
	if (!sfx)
		return NULL;
	sfx->rate = rate;
	sfx->frames = frames;
	sfx->channels = channels;
	sfx->state = PS3_SFX_READY;
	sfx->heap_samples = 0;
	sfx->job = NULL;
	sfx->samples = (INT16 *)(((uintptr_t)(sfx + 1) + 15) & ~(uintptr_t)15);
	return sfx;
}

static boolean PS3_ParseDmx(const UINT8 *data, size_t length, UINT32 *rate, UINT32 *frames)
{
	UINT8 *cursor = (UINT8 *)data;
	UINT16 version, sound_rate;
	UINT32 count;
	if (length < 8)
		return false;
	version = READUINT16(cursor);
	sound_rate = READUINT16(cursor);
	count = READUINT32(cursor);
	if (version != 3 || !sound_rate || count > length - 8)
		return false;
	*rate = sound_rate;
	*frames = count;
	return true;
}

static void PS3_WriteDmxSamples(const UINT8 *data, INT16 *samples, UINT32 frames)
{
	UINT32 i;
	for (i = 0; i < frames; i++)
		samples[i] = (INT16)(((INT32)data[8 + i] - 128) * 256);
}

static ps3_sfx_t *PS3_LoadDmxSfx(const UINT8 *data, size_t length)
{
	UINT32 rate, frames;
	ps3_sfx_t *sfx;
	if (!PS3_ParseDmx(data, length, &rate, &frames))
		return NULL;
	sfx = PS3_AllocSfx(rate, frames, 1);
	if (sfx)
		PS3_WriteDmxSamples(data, sfx->samples, frames);
	return sfx;
}

static boolean PS3_ParseWave(const UINT8 *data, size_t length, ps3_wave_t *wave)
{
	const UINT8 *format = NULL;
	const UINT8 *samples = NULL;
	UINT32 format_size = 0, sample_size = 0;
	UINT32 rate = 0;
	UINT16 encoding = 0, channels = 0, bits = 0, block_align = 0;
	size_t cursor = 12;
	if (length < 12 || memcmp(data, "RIFF", 4) || memcmp(data + 8, "WAVE", 4))
		return false;
	while (cursor + 8 <= length)
	{
		UINT32 chunk_size = PS3_ReadLE32(data + cursor + 4);
		size_t payload = cursor + 8;
		if (chunk_size > length - payload)
			return false;
		if (!memcmp(data + cursor, "fmt ", 4))
		{
			format = data + payload;
			format_size = chunk_size;
		}
		else if (!memcmp(data + cursor, "data", 4))
		{
			samples = data + payload;
			sample_size = chunk_size;
		}
		cursor = payload + chunk_size + (chunk_size & 1U);
	}
	if (!format || format_size < 16 || !samples)
		return false;
	encoding = PS3_ReadLE16(format);
	channels = PS3_ReadLE16(format + 2);
	rate = PS3_ReadLE32(format + 4);
	block_align = PS3_ReadLE16(format + 12);
	bits = PS3_ReadLE16(format + 14);
	if (encoding != 1 || (channels != 1 && channels != 2)
		|| (bits != 8 && bits != 16) || !rate
		|| block_align != channels * (bits / 8) || sample_size % block_align)
		return false;
	wave->samples = samples;
	wave->rate = rate;
	wave->frames = sample_size / block_align;
	wave->channels = channels;
	wave->bits = bits;
	wave->block_align = block_align;
	return true;
}

static void PS3_WriteWaveSamples(const ps3_wave_t *wave, INT16 *samples)
{
	UINT32 frame;
	UINT16 channel;
	UINT16 bytes = wave->bits / 8;
	for (frame = 0; frame < wave->frames; frame++)
		for (channel = 0; channel < wave->channels; channel++)
		{
			size_t sample = (size_t)frame * wave->block_align + (size_t)channel * bytes;
			if (wave->bits == 8)
				samples[(size_t)frame * wave->channels + channel] = (INT16)(((INT32)wave->samples[sample] - 128) * 256);
			else
				samples[(size_t)frame * wave->channels + channel] = (INT16)PS3_ReadLE16(wave->samples + sample);
		}
}

static ps3_sfx_t *PS3_LoadWaveSfx(const UINT8 *data, size_t length)
{
	ps3_wave_t wave;
	ps3_sfx_t *sfx;
	if (!PS3_ParseWave(data, length, &wave))
		return NULL;
	sfx = PS3_AllocSfx(wave.rate, wave.frames, (UINT8)wave.channels);
	if (sfx)
		PS3_WriteWaveSamples(&wave, sfx->samples);
	return sfx;
}

// On success the decoder stays open and the caller must ov_clear it.
static boolean PS3_OpenOggLump(ps3_memory_stream_t *stream, OggVorbis_File *decoder,
	UINT32 *frames, UINT32 *rate, UINT8 *channels)
{
	vorbis_info *info;
	ogg_int64_t total_frames;
	long links;
	long link;
	if (ov_open_callbacks(stream, decoder, NULL, 0, ps3_ogg_callbacks) != 0)
		return false;
	info = ov_info(decoder, -1);
	total_frames = ov_pcm_total(decoder, -1);
	links = ov_streams(decoder);
	if (!info || total_frames <= 0 || total_frames > UINT32_MAX
		|| info->channels < 1 || info->channels > 2 || info->rate <= 0
		|| info->rate > PS3_MUSIC_RATE_LIMIT || links < 1)
	{
		ov_clear(decoder);
		return false;
	}
	for (link = 0; link < links; link++)
	{
		vorbis_info *part = ov_info(decoder, (int)link);
		if (!part || part->channels != info->channels || part->rate != info->rate)
		{
			ov_clear(decoder);
			return false;
		}
	}
	*frames = (UINT32)total_frames;
	*rate = (UINT32)info->rate;
	*channels = (UINT8)info->channels;
	return true;
}

static UINT32 PS3_ReadOggFrames(OggVorbis_File *decoder, INT16 *samples, UINT32 frames, UINT8 channels)
{
	UINT32 written = 0;
	INT32 bitstream = 0;
	while (written < frames)
	{
		size_t remaining = (size_t)(frames - written) * channels * sizeof(INT16);
		int request = remaining > INT_MAX ? INT_MAX : (int)remaining;
		int bytes = ov_read(decoder, (char *)(samples + (size_t)written * channels),
			request, 1, 2, 1, &bitstream);
		if (bytes <= 0)
			break;
		written += (UINT32)(bytes / (channels * sizeof(INT16)));
	}
	return written;
}

static ps3_sfx_t *PS3_LoadOggSfx(const UINT8 *data, size_t length)
{
	ps3_memory_stream_t stream;
	OggVorbis_File decoder;
	ps3_sfx_t *sfx;
	UINT32 frames, rate, written;
	UINT8 channels;
	stream.data = data;
	stream.length = length;
	stream.position = 0;
	if (!PS3_OpenOggLump(&stream, &decoder, &frames, &rate, &channels))
		return NULL;
	sfx = PS3_AllocSfx(rate, frames, channels);
	if (!sfx)
	{
		ov_clear(&decoder);
		return NULL;
	}
	written = PS3_ReadOggFrames(&decoder, sfx->samples, sfx->frames, sfx->channels);
	ov_clear(&decoder);
	if (written != sfx->frames)
	{
		Z_Free(sfx);
		return NULL;
	}
	return sfx;
}

// Decode thread only: no Z_*, W_*, CONS_* or I_OutputMsg here.
// Reserves and charges the sample buffer and records the format in the job.
static INT16 *PS3_JobAlloc(ps3_sfx_job_t *job, UINT32 rate, UINT32 frames, UINT8 channels)
{
	size_t size = (size_t)frames * channels * sizeof(INT16);
	INT16 *samples;
	if (!PS3_FormatOk(rate, frames, channels) || !ps3_mem_can_alloc(size))
		return NULL;
	ps3_mem_charge_external((int64_t)size);
	samples = memalign(16, size);
	if (!samples)
	{
		ps3_mem_charge_external(-(int64_t)size);
		return NULL;
	}
	job->samples = samples;
	job->frames = frames;
	job->rate = rate;
	job->channels = channels;
	job->charged = size;
	return samples;
}

// Decode thread only. Undoes PS3_JobAlloc after a failed decode.
static void PS3_JobDrop(ps3_sfx_job_t *job)
{
	free(job->samples);
	ps3_mem_charge_external(-(int64_t)job->charged);
	job->samples = NULL;
	job->charged = 0;
}

static boolean PS3_DecodeDmxJob(const UINT8 *data, UINT32 rate, UINT32 frames, ps3_sfx_job_t *job)
{
	INT16 *samples = PS3_JobAlloc(job, rate, frames, 1);
	if (!samples)
		return false;
	PS3_WriteDmxSamples(data, samples, frames);
	return true;
}

static boolean PS3_DecodeWaveJob(const ps3_wave_t *wave, ps3_sfx_job_t *job)
{
	INT16 *samples = PS3_JobAlloc(job, wave->rate, wave->frames, (UINT8)wave->channels);
	if (!samples)
		return false;
	PS3_WriteWaveSamples(wave, samples);
	return true;
}

static boolean PS3_DecodeOggJob(const UINT8 *data, size_t length, ps3_sfx_job_t *job)
{
	ps3_memory_stream_t stream;
	OggVorbis_File decoder;
	UINT32 frames, rate;
	UINT8 channels;
	boolean ok = false;
	stream.data = data;
	stream.length = length;
	stream.position = 0;
	if (!PS3_OpenOggLump(&stream, &decoder, &frames, &rate, &channels))
		return false;
	if (PS3_JobAlloc(job, rate, frames, channels))
	{
		ok = PS3_ReadOggFrames(&decoder, job->samples, frames, channels) == frames;
		if (!ok)
			PS3_JobDrop(job);
	}
	ov_clear(&decoder);
	return ok;
}

// Decode thread only. Detects DMX, then WAVE, then OGG, the same order I_GetSfx uses.
static boolean PS3_DecodeSfxBytes(const UINT8 *data, size_t length, ps3_sfx_job_t *job)
{
	ps3_wave_t wave;
	UINT32 rate, frames;
	if (length >= 8 && PS3_ParseDmx(data, length, &rate, &frames))
		return PS3_DecodeDmxJob(data, rate, frames, job);
	if (length >= 12 && PS3_ParseWave(data, length, &wave))
		return PS3_DecodeWaveJob(&wave, job);
	if (length >= 4 && !memcmp(data, "OggS", 4))
		return PS3_DecodeOggJob(data, length, job);
	return false;
}

// Decode thread only. Keeps one unbuffered FILE on the last path so each read is one lv2 call.
static boolean PS3_ReadFileRange(const char *path, unsigned long position, size_t size, UINT8 *buffer)
{
	if (!decode_file || strcmp(decode_file_path, path))
	{
		if (decode_file)
			fclose(decode_file);
		decode_file = fopen(path, "rb");
		decode_file_path[0] = '\0';
		if (!decode_file)
			return false;
		if (setvbuf(decode_file, NULL, _IONBF, 0) != 0)
		{
			fclose(decode_file);
			decode_file = NULL;
			return false;
		}
		strcpy(decode_file_path, path);
	}
	if (fseek(decode_file, (long)position, SEEK_SET) != 0)
		return false;
	return fread(buffer, 1, size, decode_file) == size;
}

// Decode thread only. Reads the raw lump into a temporary buffer, decodes it, then frees and refunds the buffer.
static boolean PS3_DecodeJobFile(ps3_sfx_job_t *job)
{
	UINT8 *bytes;
	boolean ok = false;
	if (!ps3_mem_can_alloc(job->size))
		return false;
	ps3_mem_charge_external((int64_t)job->size);
	bytes = malloc(job->size);
	if (bytes)
	{
		if (PS3_ReadFileRange(job->path, job->position, job->size, bytes))
			ok = PS3_DecodeSfxBytes(bytes, job->size, job);
		free(bytes);
	}
	ps3_mem_charge_external(-(int64_t)job->size);
	return ok;
}

// Decode thread only.
static void PS3_DecodeSfxJob(ps3_sfx_job_t *job)
{
	boolean ok = job->from_file ? PS3_DecodeJobFile(job) : PS3_DecodeSfxBytes(job->lump, job->length, job);
	PS3_LWSYNC();
	job->state = ok ? PS3_JOB_DONE_OK : PS3_JOB_DONE_FAIL;
}

// Decode thread only. Returns true if a job was taken from the queue.
static boolean PS3_DecodeQueuedSfx(void)
{
	UINT32 head = sfx_queue_head;
	UINT32 index;
	if (head == sfx_queue_tail)
		return false;
	// Order the tail load before the slot load.
	PS3_LWSYNC();
	index = sfx_queue[head & (PS3_SFX_JOBS - 1)];
	// Order the slot load before the head store that frees the slot.
	PS3_LWSYNC();
	sfx_queue_head = head + 1;
	PS3_DecodeSfxJob(&sfx_jobs[index]);
	return true;
}

// Main thread. Returns a free job slot when the decode thread can take one more.
static ps3_sfx_job_t *PS3_ClaimJob(void)
{
	UINT32 index;
	if (!sound_started || !decode_thread_created || sfx_queue_tail - sfx_queue_head >= PS3_SFX_JOBS)
		return NULL;
	for (index = 0; index < PS3_SFX_JOBS; index++)
		if (sfx_jobs[index].state == PS3_JOB_FREE)
			return &sfx_jobs[index];
	return NULL;
}

static void PS3_SetJobName(ps3_sfx_job_t *job, const sfxinfo_t *sfxinfo)
{
	job->name[0] = '\0';
	if (sfxinfo->name)
	{
		strncpy(job->name, sfxinfo->name, sizeof(job->name) - 1);
		job->name[sizeof(job->name) - 1] = '\0';
	}
}

// Main thread. Makes the job's PENDING header and queues the job; NULL leaves the job free.
static ps3_sfx_t *PS3_PublishJob(ps3_sfx_job_t *job)
{
	UINT32 tail = sfx_queue_tail;
	UINT32 index = (UINT32)(job - sfx_jobs);
	ps3_sfx_t *sfx = Z_Malloc(sizeof(*sfx), PU_SOUND, NULL);
	if (!sfx)
		return NULL;
	sfx->rate = 0;
	sfx->frames = 0;
	sfx->channels = 0;
	sfx->state = PS3_SFX_PENDING;
	sfx->heap_samples = 0;
	sfx->samples = NULL;
	sfx->job = job;
	job->sfx = sfx;
	job->samples = NULL;
	job->frames = 0;
	job->rate = 0;
	job->channels = 0;
	job->charged = 0;
	job->state = PS3_JOB_QUEUED;
	// Publish the job fields before the index the decode thread will read.
	PS3_LWSYNC();
	sfx_queue[tail & (PS3_SFX_JOBS - 1)] = index;
	PS3_LWSYNC();
	sfx_queue_tail = tail + 1;
	return sfx;
}

// Main thread. Returns a PENDING header, or NULL when no job or queue room is left.
static ps3_sfx_t *PS3_QueueOggSfx(const UINT8 *lump, size_t length, const sfxinfo_t *sfxinfo)
{
	ps3_sfx_job_t *job = PS3_ClaimJob();
	ps3_sfx_t *sfx;
	UINT8 *copy;
	if (!job || !ps3_mem_can_alloc(length))
		return NULL;
	// Private copy: the zone lump is a shared cache block that the main thread may free.
	copy = malloc(length);
	if (!copy)
		return NULL;
	memcpy(copy, lump, length);
	ps3_mem_charge_external((int64_t)length);
	job->lump = copy;
	job->length = length;
	job->from_file = 0;
	PS3_SetJobName(job, sfxinfo);
	sfx = PS3_PublishJob(job);
	if (!sfx)
	{
		job->lump = NULL;
		job->length = 0;
		free(copy);
		ps3_mem_charge_external(-(int64_t)length);
	}
	return sfx;
}

// Main thread. Queues a job that reads an uncompressed lump from its file; NULL when the lump does not qualify.
static ps3_sfx_t *PS3_QueueFileSfx(const sfxinfo_t *sfxinfo)
{
	UINT16 wad = WADFILENUM(sfxinfo->lumpnum);
	UINT16 lump = LUMPNUM(sfxinfo->lumpnum);
	const lumpinfo_t *l;
	ps3_sfx_job_t *job;
	if (wad >= numwadfiles || !wadfiles[wad] || lump >= wadfiles[wad]->numlumps)
		return NULL;
	l = &wadfiles[wad]->lumpinfo[lump];
	if (l->compression != CM_NOCOMPRESSION || !l->size || l->size != (size_t)l->disksize)
		return NULL;
	if (strlen(wadfiles[wad]->filename) >= PS3_JOB_PATH)
		return NULL;
	job = PS3_ClaimJob();
	if (!job)
		return NULL;
	strcpy(job->path, wadfiles[wad]->filename);
	job->position = l->position;
	job->size = l->size;
	job->lump = NULL;
	job->length = 0;
	job->from_file = 1;
	PS3_SetJobName(job, sfxinfo);
	return PS3_PublishJob(job);
}

// Main thread. Logs the unsupported-format message once per run.
static void PS3_LogUnsupportedSfx(const char *name)
{
	if (unknown_sfx_logged)
		return;
	unknown_sfx_logged = 1;
	I_OutputMsg("I_GetSfx: unsupported sound format for %s\n", name && name[0] ? name : "(unnamed)");
}

void *I_GetSfx(sfxinfo_t *sfxinfo)
{
	UINT8 *lump;
	size_t length;
	ps3_sfx_t *sfx = NULL;
	if (!sfxinfo)
		return NULL;
	if (sfxinfo->lumpnum == LUMPERROR)
		sfxinfo->lumpnum = S_GetSfxLumpNum(sfxinfo);
	if (sfxinfo->lumpnum == LUMPERROR)
		return NULL;
#ifdef _PS3
	PS3_Perf_Begin(PS3_PERF_SFXLOAD);
	PS3_Perf_Count(PS3_PERF_CNT_SFXLOAD, 1);
#endif
	length = W_LumpLength(sfxinfo->lumpnum);
	sfxinfo->length = length;
	sfx = PS3_QueueFileSfx(sfxinfo);
	if (!sfx)
	{
		lump = W_CacheLumpNum(sfxinfo->lumpnum, PU_SOUND);
		if (!lump)
		{
#ifdef _PS3
			PS3_Perf_End(PS3_PERF_SFXLOAD);
#endif
			return NULL;
		}
		if (length >= 8)
			sfx = PS3_LoadDmxSfx(lump, length);
		if (!sfx && length >= 12)
			sfx = PS3_LoadWaveSfx(lump, length);
		if (!sfx && length >= 4 && !memcmp(lump, "OggS", 4))
		{
			sfx = PS3_QueueOggSfx(lump, length, sfxinfo);
			if (!sfx)
				sfx = PS3_LoadOggSfx(lump, length);
		}
		Z_Free(lump);
		if (!sfx)
			PS3_LogUnsupportedSfx(sfxinfo->name);
	}
#ifdef _PS3
	PS3_Perf_End(PS3_PERF_SFXLOAD);
#endif
	return sfx;
}

static UINT8 PS3_PanLeft(UINT8 separation)
{
	UINT32 value = ((UINT32)(255 - separation)) << 1;
	return (UINT8)(value > 255 ? 255 : value);
}

static UINT8 PS3_PanRight(UINT8 separation)
{
	UINT32 value = (UINT32)separation << 1;
	return (UINT8)(value > 255 ? 255 : value);
}

// Same gain math the old PPE mixer used: volume/128 * pan/255 as 16.16.
static void PS3_VoiceGains(UINT8 volume, UINT8 separation, INT32 *left_gain, INT32 *right_gain)
{
	UINT32 scaled_volume = (((UINT32)volume + 1) * sfx_volume) / 62;
	UINT32 gain = scaled_volume > 128 ? 128 : scaled_volume;
	UINT32 left = PS3_PanLeft(separation);
	UINT32 right = PS3_PanRight(separation);
	*left_gain = (INT32)((gain * left << 16) / (128 * 255));
	*right_gain = (INT32)((gain * right << 16) / (128 * 255));
}

// Main thread only; drops the command (logged once) when the SPU ring is full.
static boolean PS3_PushCmd(const spumix_cmd_t *cmd)
{
	volatile spumix_ctrl_t *control = PS3_Audio_Ctrl();
	volatile const spumix_status_t *state = PS3_Audio_Status();
	spumix_cmd_t *ring = PS3_Audio_Cmds();
	UINT32 write;
	if (!sound_started)
		return false;
	write = control->cmd_write;
	if (write - state->cmd_read >= SPUMIX_CMD_COUNT)
	{
		if (!cmd_full_logged)
		{
			cmd_full_logged = 1;
			I_OutputMsg("PS3 sound: SPU command ring full, dropping commands\n");
		}
		return false;
	}
	// Order the cmd_read load before overwriting a slot the SPU may still be reading.
	PS3_LWSYNC();
	ring[write & (SPUMIX_CMD_COUNT - 1)] = *cmd;
	PS3_LWSYNC();
	control->cmd_write = write + 1;
	return true;
}

static boolean PS3_VoiceDone(INT32 handle)
{
	UINT32 done = ((UINT32)voices[handle].seq << 16) | SPUMIX_VOICE_DONE;
	return PS3_Audio_Status()->voice[handle] == done;
}

static void PS3_WaitCommands(UINT32 target)
{
	volatile const spumix_status_t *state = PS3_Audio_Status();
	UINT32 polls;
	for (polls = 0; (INT32)(state->cmd_read - target) < 0; polls++)
	{
		if (polls >= PS3_SFX_WAIT_POLLS)
		{
			if (!sfx_wait_logged)
			{
				sfx_wait_logged = 1;
				I_OutputMsg("PS3 sound: SPU did not drain stop commands before freeing a sample\n");
			}
			return;
		}
		usleep(PS3_SFX_WAIT_US);
	}
}

// Main thread. Sends START for voices that were waiting on this sample, drops them if it failed.
static void PS3_PushStart(INT32 channel)
{
	ps3_voice_t *voice = &voices[channel];
	ps3_sfx_t *sfx = voice->sfx;
	spumix_cmd_t cmd;
	memset(&cmd, 0, sizeof(cmd));
	cmd.type = SPUMIX_CMD_START;
	cmd.samples_ea = (uint64_t)(uintptr_t)sfx->samples;
	cmd.frames = sfx->frames;
	cmd.step = (UINT32)(((UINT64)sfx->rate << 16) / PS3_AUDIO_RATE);
	if (!cmd.step)
		cmd.step = 1;
	cmd.left_gain = voice->left_gain;
	cmd.right_gain = voice->right_gain;
	cmd.seq = voice->seq;
	cmd.channels = sfx->channels;
	cmd.voice = (UINT16)channel;
	PS3_PushCmd(&cmd);
}

// Main thread. Publishes finished decode jobs; orphans (sfx freed while pending) only release memory.
static void PS3_RetireJobs(void)
{
	INT32 i;
	for (i = 0; i < PS3_SFX_JOBS; i++)
	{
		ps3_sfx_job_t *job = &sfx_jobs[i];
		ps3_sfx_t *sfx;
		UINT8 state = job->state;
		INT32 channel;
		if (state != PS3_JOB_DONE_OK && state != PS3_JOB_DONE_FAIL)
			continue;
		// Read the decode results only after seeing the DONE state.
		PS3_LWSYNC();
		sfx = job->sfx;
		// Jobs failed by I_ShutdownSound were never decoded, so they say nothing about the format.
		if (state == PS3_JOB_DONE_FAIL && job->from_file && sound_started)
			PS3_LogUnsupportedSfx(job->name);
		if (sfx)
		{
			sfx->job = NULL;
			if (state == PS3_JOB_DONE_OK)
			{
				sfx->samples = job->samples;
				sfx->frames = job->frames;
				sfx->rate = job->rate;
				sfx->channels = job->channels;
				sfx->heap_samples = 1;
				sfx->state = PS3_SFX_READY;
			}
			else
				sfx->state = PS3_SFX_FAILED;
			for (channel = 0; channel < PS3_SFX_CHANNELS; channel++)
			{
				ps3_voice_t *voice = &voices[channel];
				if (voice->sfx != sfx || !voice->pending)
					continue;
				voice->pending = 0;
				if (sfx->state == PS3_SFX_READY && voice->requested)
					PS3_PushStart(channel);
				else
					voice->requested = 0;
			}
		}
		else if (state == PS3_JOB_DONE_OK)
		{
			free(job->samples);
			ps3_mem_charge_external(-(int64_t)job->charged);
		}
		free(job->lump);
		ps3_mem_charge_external(-(int64_t)job->length);
		job->lump = NULL;
		job->samples = NULL;
		job->sfx = NULL;
		job->charged = 0;
		PS3_LWSYNC();
		job->state = PS3_JOB_FREE;
	}
}

void I_FreeSfx(sfxinfo_t *sfxinfo)
{
	ps3_sfx_t *sfx;
	INT32 i;
	if (!sfxinfo)
		return;
	sfx = sfxinfo->data;
	if (sfx && sfx->state == PS3_SFX_PENDING)
	{
		// The job outlives the sample; it becomes an orphan and is retired later.
		if (sfx->job)
			sfx->job->sfx = NULL;
		for (i = 0; i < PS3_SFX_CHANNELS; i++)
		{
			if (voices[i].sfx != sfx)
				continue;
			voices[i].requested = 0;
			voices[i].pending = 0;
			voices[i].sfx = NULL;
		}
	}
	else if (sfx && sfx->state == PS3_SFX_READY)
	{
		for (i = 0; i < PS3_SFX_CHANNELS; i++)
		{
			ps3_voice_t *voice = &voices[i];
			if (voice->sfx != sfx)
				continue;
			if (voice->requested && !PS3_VoiceDone(i))
			{
				spumix_cmd_t cmd;
				memset(&cmd, 0, sizeof(cmd));
				cmd.type = SPUMIX_CMD_STOP;
				cmd.voice = (UINT16)i;
				PS3_PushCmd(&cmd);
			}
			voice->sfx = NULL;
			voice->requested = 0;
		}
		// A queued STOP or a START that replaces this sample leaves the SPU reading it until the ring drains.
		if (sound_started && PS3_Audio_Ctrl()->cmd_write != PS3_Audio_Status()->cmd_read)
			PS3_WaitCommands(PS3_Audio_Ctrl()->cmd_write);
		if (sfx->heap_samples)
		{
			free(sfx->samples);
			ps3_mem_charge_external(-(int64_t)PS3_SfxBytes(sfx));
		}
	}
	if (sfx)
		Z_Free(sfx);
	sfxinfo->data = NULL;
	sfxinfo->lumpnum = LUMPERROR;
}

INT32 I_StartSound(sfxenum_t id, UINT8 volume, UINT8 separation, UINT8 pitch, UINT8 priority, INT32 channel)
{
	ps3_sfx_t *sfx;
	ps3_voice_t *voice;
	INT32 left_gain, right_gain;
	(void)pitch;
	(void)priority;
	PS3_RetireJobs();
	if (channel < 0 || channel >= PS3_SFX_CHANNELS || id < 0 || id >= NUMSFX)
		return -1;
	sfx = S_sfx[id].data;
	if (!sfx || sfx->state == PS3_SFX_FAILED
		|| (sfx->state == PS3_SFX_READY && (!sfx->frames || !sfx->rate)))
		return -1;
	PS3_VoiceGains(volume, separation, &left_gain, &right_gain);
	voice = &voices[channel];
	voice->sfx = sfx;
	voice->seq++;
	voice->requested = 1;
	voice->pending = sfx->state == PS3_SFX_PENDING ? 1 : 0;
	voice->left_gain = left_gain;
	voice->right_gain = right_gain;
	if (!voice->pending)
		PS3_PushStart(channel);
	return channel;
}

void I_StopSound(INT32 handle)
{
	spumix_cmd_t cmd;
	if (handle < 0 || handle >= PS3_SFX_CHANNELS)
		return;
	voices[handle].requested = 0;
	voices[handle].pending = 0;
	memset(&cmd, 0, sizeof(cmd));
	cmd.type = SPUMIX_CMD_STOP;
	cmd.voice = (UINT16)handle;
	PS3_PushCmd(&cmd);
}

boolean I_SoundIsPlaying(INT32 handle)
{
	if (handle < 0 || handle >= PS3_SFX_CHANNELS)
		return false;
	return voices[handle].requested && (voices[handle].pending || !PS3_VoiceDone(handle));
}

void I_UpdateSoundParams(INT32 handle, UINT8 volume, UINT8 separation, UINT8 pitch)
{
	spumix_cmd_t cmd;
	INT32 left_gain, right_gain;
	(void)pitch;
	if (handle < 0 || handle >= PS3_SFX_CHANNELS)
		return;
	PS3_VoiceGains(volume, separation, &left_gain, &right_gain);
	if (voices[handle].pending)
	{
		voices[handle].left_gain = left_gain;
		voices[handle].right_gain = right_gain;
		return;
	}
	memset(&cmd, 0, sizeof(cmd));
	cmd.type = SPUMIX_CMD_PARAMS;
	cmd.voice = (UINT16)handle;
	cmd.left_gain = left_gain;
	cmd.right_gain = right_gain;
	PS3_PushCmd(&cmd);
}

void I_SetSfxVolume(UINT8 volume)
{
	sfx_volume = volume;
}

// A 15-bit weight keeps the product in 32 bits: |65535 * 32767| < 2^31.
static INT32 PS3_Interpolate(INT16 a, INT16 b, UINT32 fraction)
{
	return (INT32)a + ((((INT32)b - a) * (INT32)(fraction >> 1)) >> 15);
}

static void PS3_ResetMusicSource(void)
{
	music_source_eof = 0;
	music_source_count = 0;
	music_source_position = 0;
	music_source_fraction = 0;
	memset(music_source_buffer, 0, sizeof(music_source_buffer));
}

static boolean PS3_MusicReadMore(void)
{
	UINT32 remaining;
	UINT32 available;
	int bitstream = 0;
	int bytes;
	boolean loop_retry = false;
	vorbis_info *info;
	UINT32 frames;
	UINT32 i;
	if (!music_decoder_open || music_source_eof)
		return false;
	if (music_source_position)
	{
		remaining = music_source_count - music_source_position;
		if (remaining)
			memmove(music_source_buffer,
				music_source_buffer + (size_t)music_source_position * 2,
				(size_t)remaining * 2 * sizeof(INT16));
		music_source_count = remaining;
		music_source_position = 0;
	}
	available = PS3_MUSIC_SOURCE_FRAMES - music_source_count;
	if (!available)
		return false;
	if (available > PS3_MUSIC_DECODE_FRAMES)
		available = PS3_MUSIC_DECODE_FRAMES;
	for (;;)
	{
		bytes = ov_read(music_dec, (char *)music_decode_buffer,
			(int)(available * music_source_channels * sizeof(INT16)), 1, 2, 1, &bitstream);
		if (bytes != 0)
			break;
		if (music_looping && !loop_retry)
		{
			ogg_int64_t total = ov_pcm_total(music_dec, -1);
			ogg_int64_t target = music_loop_sample;
			if (target < 0 || target >= total)
				target = 0;
			if (total > 0 && ov_pcm_seek(music_dec, target) == 0)
			{
				loop_retry = true;
				continue;
			}
		}
		break;
	}
	if (bytes == 0)
	{
		music_source_eof = 1;
		return false;
	}
	if (bytes < 0)
	{
		music_source_eof = 1;
		music_error_code = bytes;
		music_error_pending = 1;
		return false;
	}
	info = ov_info(music_dec, bitstream);
	if (!info || info->channels != music_source_channels || info->rate != (long)music_source_rate)
	{
		music_source_eof = 1;
		return false;
	}
	frames = (UINT32)bytes / (music_source_channels * sizeof(INT16));
	if (!frames)
	{
		music_source_eof = 1;
		return false;
	}
	for (i = 0; i < frames; i++)
	{
		if (music_source_channels == 1)
		{
			music_source_buffer[(size_t)music_source_count * 2] = music_decode_buffer[i];
			music_source_buffer[(size_t)music_source_count * 2 + 1] = music_decode_buffer[i];
		}
		else
		{
			music_source_buffer[(size_t)music_source_count * 2] = music_decode_buffer[i * 2];
			music_source_buffer[(size_t)music_source_count * 2 + 1] = music_decode_buffer[i * 2 + 1];
		}
		music_source_count++;
	}
	return true;
}

static boolean PS3_MusicEnsureSource(void)
{
	UINT32 advance = music_source_step >> 16;
	UINT32 need = music_source_position + advance + 1;
	while (music_source_count <= need && !music_source_eof)
		if (!PS3_MusicReadMore())
			break;
	if (music_source_position + 1 < music_source_count)
		return true;
	if (music_source_eof && music_source_position < music_source_count
		&& music_source_count < PS3_MUSIC_SOURCE_FRAMES)
	{
		music_source_buffer[(size_t)music_source_count * 2] =
			music_source_buffer[(size_t)(music_source_count - 1) * 2];
		music_source_buffer[(size_t)music_source_count * 2 + 1] =
			music_source_buffer[(size_t)(music_source_count - 1) * 2 + 1];
		music_source_count++;
		return true;
	}
	return false;
}

static UINT32 PS3_MusicDecodeFrames(INT16 *output, UINT32 requested)
{
	UINT32 produced = 0;
	while (produced < requested)
	{
		UINT32 position;
		INT32 left, right;
		if (!PS3_MusicEnsureSource())
			break;
		position = music_source_position;
		left = PS3_Interpolate(music_source_buffer[position * 2],
			music_source_buffer[(position + 1) * 2], music_source_fraction);
		right = PS3_Interpolate(music_source_buffer[position * 2 + 1],
			music_source_buffer[(position + 1) * 2 + 1], music_source_fraction);
		output[produced * 2] = (INT16)left;
		output[produced * 2 + 1] = (INT16)right;
		produced++;
		music_source_fraction += music_source_step;
		music_source_position += music_source_fraction >> 16;
		music_source_fraction &= 0xffff;
		if (music_source_eof && music_source_position >= music_source_count)
			break;
	}
	return produced;
}

// Decoder mutex held. A new generation empties the FIFO on the SPU side too.
static void PS3_MusicClearLocked(void)
{
	music_gen++;
	music_write = 0;
	music_fifo_eof = 0;
	PS3_LWSYNC();
	PS3_Audio_Ctrl()->music_state = (UINT64)music_gen << 32;
}

// Frames the SPU has consumed in the current generation.
static UINT32 PS3_MusicReadCount(void)
{
	UINT64 state = PS3_Audio_Status()->music_read;
	// Order the read before FIFO stores that may reuse slots the SPU just consumed.
	PS3_LWSYNC();
	return (UINT32)(state >> 32) == music_gen ? (UINT32)state : 0;
}

static void PS3_PublishMusicFlags(void)
{
	volatile spumix_ctrl_t *control = PS3_Audio_Ctrl();
	control->music_flags = (music_playing ? SPUMIX_MUSIC_PLAYING : 0)
		| (song_paused ? SPUMIX_MUSIC_PAUSED : 0);
	control->music_volume = (UINT32)music_volume * 128 / 31;
}

// Decoder mutex held. Frees the buffer and refunds its charge.
static void PS3_MusicFreeBufLocked(ps3_music_buf_t *buf)
{
	if (buf->data)
	{
		free(buf->data);
		ps3_mem_charge_external(-(int64_t)buf->size);
	}
	buf->data = NULL;
	buf->size = 0;
}

// Decoder mutex held. Matches a cache entry or a request by path, position and size.
static boolean PS3_MusicKeyMatch(const ps3_music_buf_t *buf, const char *path, unsigned long position, size_t size)
{
	return buf->data && buf->size == size && buf->position == position && !strcmp(buf->path, path);
}

// Decoder mutex held. Moves the cached buffer with the request's key out of the cache.
static boolean PS3_MusicCacheTakeLocked(const ps3_music_req_t *req, ps3_music_buf_t *buf)
{
	INT32 i;
	for (i = 0; i < 2; i++)
	{
		if (!PS3_MusicKeyMatch(&music_cache[i], req->path, req->position, req->size))
			continue;
		*buf = music_cache[i];
		memset(&music_cache[i], 0, sizeof(music_cache[i]));
		return true;
	}
	return false;
}

// Decoder mutex held. Frees the least recently used cached buffer; false if the cache is empty.
static boolean PS3_MusicEvictLocked(void)
{
	ps3_music_buf_t *oldest = NULL;
	INT32 i;
	for (i = 0; i < 2; i++)
		if (music_cache[i].data && (!oldest || music_cache[i].stamp < oldest->stamp))
			oldest = &music_cache[i];
	if (!oldest)
		return false;
	PS3_MusicFreeBufLocked(oldest);
	return true;
}

// Decoder mutex held. Evicts cached songs until a read of size fits the budget, or the cache is empty.
static void PS3_MusicMakeRoomLocked(size_t size)
{
	while (!ps3_mem_can_alloc(size))
		if (!PS3_MusicEvictLocked())
			break;
}

// Decoder mutex held. Returns a free cache slot, else the least recently used one.
static ps3_music_buf_t *PS3_MusicCacheSlotLocked(void)
{
	ps3_music_buf_t *slot = &music_cache[0];
	INT32 i;
	for (i = 0; i < 2; i++)
	{
		if (!music_cache[i].data)
			return &music_cache[i];
		if (music_cache[i].stamp < slot->stamp)
			slot = &music_cache[i];
	}
	return slot;
}

// Decoder mutex held. Caches the buffer in one of two LRU slots while memory has room; else frees it.
static void PS3_MusicRetireLocked(ps3_music_buf_t *buf)
{
	uint64_t used;
	ps3_music_buf_t *slot;
	INT32 i;
	if (!buf->data)
		return;
	used = ps3_mem_get_zone_bytes() + ps3_mem_get_lua_bytes() + ps3_mem_get_external_bytes();
	if (used * 10 >= ps3_mem_get_budget_bytes() * 7)
	{
		PS3_MusicEvictLocked();
		PS3_MusicFreeBufLocked(buf);
		return;
	}
	for (i = 0; i < 2; i++)
	{
		if (PS3_MusicKeyMatch(&music_cache[i], buf->path, buf->position, buf->size))
		{
			music_cache[i].stamp = ++music_cache_clock;
			PS3_MusicFreeBufLocked(buf);
			return;
		}
	}
	slot = PS3_MusicCacheSlotLocked();
	PS3_MusicFreeBufLocked(slot);
	*slot = *buf;
	slot->stamp = ++music_cache_clock;
	buf->data = NULL;
	buf->size = 0;
}

// Decoder mutex held. Drops a pending or in-flight load; the decode thread discards its result by id.
static void PS3_CancelLoadLocked(void)
{
	if (music_loading)
		music_loaded = 0;
	music_loading = 0;
	music_request_pending = 0;
	music_request_id++;
	music_pending_play = 0;
	music_pending_looping = 0;
	music_pending_position_ms = 0;
	music_pending_loop_set = 0;
	music_pending_loop_ms = 0;
	music_seek_pending = 0;
}

// Decode thread only. Reads the song into a new buffer charged to the budget.
static boolean PS3_MusicReadBuffer(const ps3_music_req_t *req, ps3_music_buf_t *buf)
{
	if (!ps3_mem_can_alloc(req->size))
		return false;
	ps3_mem_charge_external((int64_t)req->size);
	buf->data = malloc(req->size);
	if (buf->data && PS3_ReadFileRange(req->path, req->position, req->size, buf->data))
	{
		buf->size = req->size;
		buf->position = req->position;
		strcpy(buf->path, req->path);
		return true;
	}
	free(buf->data);
	buf->data = NULL;
	ps3_mem_charge_external(-(int64_t)req->size);
	return false;
}

static UINT32 PS3_DecoderLengthMs(OggVorbis_File *decoder)
{
	double seconds = ov_time_total(decoder, -1);
	double milliseconds;
	if (seconds <= 0.0)
		return 0;
	milliseconds = seconds * 1000.0;
	return milliseconds > UINT32_MAX ? UINT32_MAX : (UINT32)milliseconds;
}

// Caller owns the decoder (decoder mutex held once installed). Wraps the position like I_SetSongPosition.
static boolean PS3_SeekDecoder(OggVorbis_File *decoder, UINT32 loop_ms, UINT32 position, UINT32 *start_ms)
{
	vorbis_info *info = ov_info(decoder, -1);
	UINT32 length;
	ogg_int64_t sample;
	if (!info || info->rate <= 0)
		return false;
	length = PS3_DecoderLengthMs(decoder);
	if (length && position >= length)
	{
		UINT32 loop_length = length > loop_ms ? length - loop_ms : 0;
		position = loop_length ? position % loop_length : 0;
	}
	sample = (ogg_int64_t)((UINT64)position * (UINT32)info->rate / 1000);
	if (ov_pcm_seek(decoder, sample) != 0)
		return false;
	*start_ms = position;
	return true;
}

// Reads LOOPPOINT or LOOPMS from a decoder that is not installed yet.
static void PS3_ParseLoopComments(OggVorbis_File *decoder, UINT32 *loop_ms, ogg_int64_t *loop_sample)
{
	vorbis_comment *comment = ov_comment(decoder, -1);
	vorbis_info *info;
	ogg_int64_t total;
	int i;
	*loop_ms = 0;
	*loop_sample = 0;
	if (!comment)
		return;
	for (i = 0; i < comment->comments; i++)
	{
		const char *value = comment->user_comments[i];
		if (!value)
			continue;
		if (!strncmp(value, "LOOPPOINT=", 10))
		{
			long point = strtol(value + 10, NULL, 10);
			double seconds = (44.1 + (double)point) / 44100.0;
			*loop_ms = seconds <= 0.0 ? 0 : (UINT32)(seconds * 1000.0);
			break;
		}
		if (!strncmp(value, "LOOPMS=", 7))
		{
			long point = strtol(value + 7, NULL, 10);
			*loop_ms = point > 0 ? (UINT32)point : 0;
			break;
		}
	}
	info = ov_info(decoder, -1);
	total = ov_pcm_total(decoder, -1);
	if (info && info->rate > 0 && total > 0)
	{
		*loop_sample = (ogg_int64_t)((UINT64)*loop_ms * (UINT32)info->rate / 1000);
		if (*loop_sample >= total)
			*loop_sample = 0;
	}
}

// Decoder mutex held. Stores the loop point wrapped to the song length; false if the decoder has no usable length.
static boolean PS3_SetLoopLocked(OggVorbis_File *decoder, UINT32 looppoint, UINT32 *loop_ms, ogg_int64_t *loop_sample)
{
	UINT32 length = PS3_DecoderLengthMs(decoder);
	vorbis_info *info;
	ogg_int64_t total;
	if (length)
		looppoint %= length;
	info = ov_info(decoder, -1);
	total = ov_pcm_total(decoder, -1);
	if (!info || info->rate <= 0 || total <= 0)
		return false;
	*loop_ms = looppoint;
	*loop_sample = (ogg_int64_t)((UINT64)looppoint * (UINT32)info->rate / 1000);
	if (*loop_sample >= total)
		*loop_sample = 0;
	return true;
}

// Decode thread only. Takes the pending load, reads and opens it off the lock, installs it if it is still current.
static boolean PS3_MusicLoadStep(void)
{
	ps3_music_req_t req;
	ps3_music_buf_t buf;
	OggVorbis_File *decoder;
	ps3_memory_stream_t *stream;
	UINT32 snap_position;
	UINT32 loop_ms = 0;
	UINT32 start_ms = 0;
	UINT32 frames = 0;
	UINT32 rate = 0;
	ogg_int64_t loop_sample = 0;
	UINT8 channels = 0;
	UINT8 slot;
	UINT8 snap_play;
	boolean from_cache = false;
	boolean decoder_open = false;
	boolean ok;
	boolean current;
	boolean installed = false;

	I_lock_mutex(&decoder_mutex);
	if (!music_request_pending)
	{
		I_unlock_mutex(decoder_mutex);
		return false;
	}
	req = music_request;
	music_request_pending = 0;
	memset(&buf, 0, sizeof(buf));
	from_cache = PS3_MusicCacheTakeLocked(&req, &buf);
	if (!from_cache)
		PS3_MusicMakeRoomLocked(req.size);
	snap_play = music_pending_play;
	snap_position = music_pending_position_ms;
	slot = music_active ^ 1;
	I_unlock_mutex(decoder_mutex);

	ok = from_cache || PS3_MusicReadBuffer(&req, &buf);
	decoder = &music_decoders[slot];
	stream = &music_streams[slot];
	if (ok)
	{
		stream->data = buf.data;
		stream->length = buf.size;
		stream->position = 0;
		decoder_open = PS3_OpenOggLump(stream, decoder, &frames, &rate, &channels);
		ok = decoder_open;
	}
	if (ok)
	{
		PS3_ParseLoopComments(decoder, &loop_ms, &loop_sample);
		if (snap_play)
			ok = PS3_SeekDecoder(decoder, loop_ms, snap_position, &start_ms);
	}

	I_lock_mutex(&decoder_mutex);
	current = req.id == music_request_id;
	// A play or position that arrived during the unlocked part is applied here, under the lock.
	if (current && ok && music_pending_play
		&& !(snap_play && snap_position == music_pending_position_ms))
		ok = PS3_SeekDecoder(decoder, loop_ms, music_pending_position_ms, &start_ms);
	if (current && ok)
	{
		if (music_decoder_open)
			ov_clear(music_dec);
		music_decoder_open = 0;
		PS3_MusicRetireLocked(&music_active_buf);
		music_active = slot;
		music_dec = decoder;
		music_str = stream;
		music_active_buf = buf;
		memset(&buf, 0, sizeof(buf));
		music_decoder_open = 1;
		installed = true;
		music_source_channels = channels;
		music_source_rate = rate;
		music_source_step = (UINT32)(((UINT64)rate << 16) / PS3_AUDIO_RATE);
		music_loop_point_ms = loop_ms;
		music_loop_sample = loop_sample;
		if (music_pending_play && music_pending_loop_set && music_pending_looping)
			PS3_SetLoopLocked(decoder, music_pending_loop_ms, &music_loop_point_ms, &music_loop_sample);
		PS3_ResetMusicSource();
		PS3_MusicClearLocked();
		music_start_ms = start_ms;
		if (music_pending_play)
		{
			music_looping = music_pending_looping;
			music_playing = 1;
		}
		music_pending_play = 0;
		music_pending_looping = 0;
		music_pending_position_ms = 0;
		music_pending_loop_set = 0;
		music_pending_loop_ms = 0;
		music_loading = 0;
		PS3_PublishMusicFlags();
	}
	else if (current)
	{
		PS3_CancelLoadLocked();
		music_playing = 0;
		PS3_PublishMusicFlags();
		music_error_code = -1;
		music_error_pending = 1;
	}
	if (!installed)
	{
		if (decoder_open)
			ov_clear(decoder);
		if (current)
			PS3_MusicFreeBufLocked(&buf);
		else
			PS3_MusicRetireLocked(&buf);
	}
	I_unlock_mutex(decoder_mutex);
	return true;
}

// Never calls I_OutputMsg or Z_*: errors only set flags that I_UpdateSound reports.
static void PS3_DecodeWorker(void *argument)
{
	volatile spumix_ctrl_t *control = PS3_Audio_Ctrl();
	(void)argument;
	while (decode_running)
	{
		boolean did_work = PS3_DecodeQueuedSfx();
		if (PS3_MusicLoadStep())
			did_work = true;
		I_lock_mutex(&decoder_mutex);
		if (music_seek_pending && music_decoder_open)
		{
			UINT32 start_ms = 0;
			music_seek_pending = 0;
			if (PS3_SeekDecoder(music_dec, music_loop_point_ms, music_seek_ms, &start_ms))
			{
				PS3_ResetMusicSource();
				PS3_MusicClearLocked();
				music_start_ms = start_ms;
			}
			did_work = true;
		}
		if (music_decoder_open && music_playing && !song_paused && !music_fifo_eof)
		{
			UINT32 free_frames = SPUMIX_MUSIC_FRAMES - (music_write - PS3_MusicReadCount());
			if (free_frames >= PS3_MUSIC_OUTPUT_FRAMES)
			{
				INT16 *fifo = PS3_Audio_MusicFifo();
				UINT32 requested = PS3_MUSIC_OUTPUT_FRAMES;
				UINT32 produced = PS3_MusicDecodeFrames(music_output_buffer, requested);
				boolean reached_end = music_source_eof && (produced < requested
					&& music_source_position >= music_source_count);
				UINT32 i;
				if (!produced && music_source_eof)
					reached_end = true;
				for (i = 0; i < produced; i++)
				{
					UINT32 index = (music_write + i) & (SPUMIX_MUSIC_FRAMES - 1);
					fifo[index * 2] = music_output_buffer[i * 2];
					fifo[index * 2 + 1] = music_output_buffer[i * 2 + 1];
				}
				PS3_LWSYNC();
				music_write += produced;
				if (reached_end)
					music_fifo_eof = 1;
				control->music_state = ((UINT64)music_gen << 32) | music_write;
				did_work = did_work || produced != 0;
			}
		}
		I_unlock_mutex(decoder_mutex);
		if (!did_work)
			usleep(PS3_DECODE_IDLE_US);
	}
	if (decode_file)
	{
		fclose(decode_file);
		decode_file = NULL;
	}
	sysThreadExit(0);
}

void I_StartupSound(void)
{
	static char decode_name[] = "kartogg";
	s32 result;
	if (sound_started)
		return;
	memset(voices, 0, sizeof(voices));
	sfx_queue_head = 0;
	sfx_queue_tail = 0;
	sfx_volume = 0;
	music_volume = 0;
	ppe_internal_volume = 100;
	fade_callback = NULL;
	fade_waiting = fade_running = 0;
	music_loaded = music_playing = song_paused = 0;
	music_looping = 0;
	if (!PS3_Audio_Init())
	{
		I_OutputMsg("I_StartupSound: PS3 audio initialization failed\n");
		return;
	}
	sound_started = true;
	I_lock_mutex(&decoder_mutex);
	music_decoder_open = 0;
	music_start_ms = 0;
	music_error_pending = 0;
	PS3_CancelLoadLocked();
	PS3_MusicClearLocked();
	I_unlock_mutex(decoder_mutex);
	I_SetInternalMusicVolume(100);

	decode_running = 1;
	result = sysThreadCreate(&decode_thread, PS3_DecodeWorker, 0, PS3_DECODE_PRIORITY,
		PS3_DECODE_STACK, THREAD_JOINABLE, decode_name);
	if (result != 0)
	{
		decode_running = 0;
		sound_started = false;
		PS3_Audio_Shutdown();
		I_OutputMsg("I_StartupSound: decode thread creation failed: 0x%08x\n", (unsigned)result);
		return;
	}
	decode_thread_created = 1;
}

void I_ShutdownSound(void)
{
	INT32 i;
	u64 result;
	if (!sound_started)
		return;
	sound_started = false;
	if (decode_thread_created)
	{
		decode_running = 0;
		sysThreadJoin(decode_thread, &result);
		decode_thread_created = 0;
	}
	// Queued jobs never decode now; failing them lets the retire pass free their lumps.
	for (i = 0; i < PS3_SFX_JOBS; i++)
		if (sfx_jobs[i].state == PS3_JOB_QUEUED)
			sfx_jobs[i].state = PS3_JOB_DONE_FAIL;
	sfx_queue_head = sfx_queue_tail;
	PS3_RetireJobs();
	PS3_Audio_Shutdown();
	for (i = 0; i < PS3_SFX_CHANNELS; i++)
	{
		voices[i].sfx = NULL;
		voices[i].requested = 0;
		voices[i].pending = 0;
	}
	I_lock_mutex(&decoder_mutex);
	music_playing = song_paused = 0;
	PS3_CancelLoadLocked();
	PS3_MusicClearLocked();
	I_unlock_mutex(decoder_mutex);
}

void I_UpdateSound(void)
{
	void (*callback)(void) = NULL;
	volatile const spumix_status_t *state = PS3_Audio_Status();
	boolean log_error = false;
	INT32 error_code = 0;

	PS3_RetireJobs();

	// Unlocked pre-check: the decode thread holds the mutex for a whole chunk, so lock only to confirm.
	if ((music_playing && music_fifo_eof) || music_error_pending)
	{
		I_lock_mutex(&decoder_mutex);
		if (music_playing && music_fifo_eof && PS3_MusicReadCount() == music_write)
		{
			music_playing = 0;
			PS3_PublishMusicFlags();
		}
		if (music_error_pending)
		{
			music_error_pending = 0;
			log_error = !unsupported_music_logged;
			error_code = music_error_code;
		}
		I_unlock_mutex(decoder_mutex);
	}
	if (log_error)
	{
		unsupported_music_logged = 1;
		I_OutputMsg("I_UpdateSound: OGG decoder reported a stream error (%d)\n", error_code);
	}

	if (fade_waiting && state->fade_done_id == fade_id)
	{
		fade_waiting = 0;
		fade_running = 0;
		callback = fade_callback;
		fade_callback = NULL;
	}
	if (callback)
		callback();
}

void I_InitMusic(void)
{
}

void I_ShutdownMusic(void)
{
	I_UnloadSong();
}

musictype_t I_SongType(void)
{
	return music_loaded ? MU_OGG : MU_NONE;
}

boolean I_SongPlaying(void)
{
	return music_loaded;
}

boolean I_SongPaused(void)
{
	return song_paused;
}

boolean I_SetSongSpeed(float speed)
{
	(void)speed;
	return false;
}

UINT32 I_GetSongLength(void)
{
	UINT32 length = 0;
	I_lock_mutex(&decoder_mutex);
	if (music_decoder_open)
		length = PS3_DecoderLengthMs(music_dec);
	I_unlock_mutex(decoder_mutex);
	return length;
}

boolean I_SetSongLoopPoint(UINT32 looppoint)
{
	boolean ok = false;
	if (!music_loaded)
		return false;
	I_lock_mutex(&decoder_mutex);
	if (music_loading)
	{
		music_pending_loop_ms = looppoint;
		music_pending_loop_set = 1;
		ok = true;
	}
	else if (music_looping && music_decoder_open)
		ok = PS3_SetLoopLocked(music_dec, looppoint, &music_loop_point_ms, &music_loop_sample);
	I_unlock_mutex(decoder_mutex);
	return ok;
}

UINT32 I_GetSongLoopPoint(void)
{
	return music_loaded ? music_loop_point_ms : 0;
}

boolean I_SetSongPosition(UINT32 position)
{
	boolean ok = false;
	I_lock_mutex(&decoder_mutex);
	if (music_loading)
	{
		music_pending_position_ms = position;
		ok = true;
	}
	else if (music_decoder_open)
	{
		// The decode thread seeks before it refills the FIFO, so no old audio is played from the new position.
		music_seek_ms = position;
		music_seek_pending = 1;
		PS3_ResetMusicSource();
		PS3_MusicClearLocked();
		ok = true;
	}
	I_unlock_mutex(decoder_mutex);
	return ok;
}

// Counts audio the SPU has consumed, like the SDL build; the decoder runs up to 1.4 s ahead.
UINT32 I_GetSongPosition(void)
{
	UINT64 position = 0;
	UINT32 length;
	I_lock_mutex(&decoder_mutex);
	if (music_loading)
		position = music_pending_position_ms;
	else if (music_decoder_open)
	{
		position = music_seek_pending ? music_seek_ms
			: music_start_ms + (UINT64)PS3_MusicReadCount() * 1000 / PS3_AUDIO_RATE;
	}
	I_unlock_mutex(decoder_mutex);
	length = I_GetSongLength();
	if (length && position >= length)
	{
		if (music_looping)
		{
			UINT32 loop = music_loop_point_ms < length ? music_loop_point_ms : 0;
			position = loop + (position - loop) % (length - loop);
		}
		else
			position = length;
	}
	return position > UINT32_MAX ? UINT32_MAX : (UINT32)position;
}

boolean I_LoadSong(char *data, size_t length)
{
	vorbis_info *info;
	long links;
	long link;
	boolean was_open;
	I_lock_mutex(&decoder_mutex);
	PS3_CancelLoadLocked();
	was_open = music_decoder_open;
	I_unlock_mutex(decoder_mutex);
	if (was_open)
		I_UnloadSong();
	if (!data || length < 4 || memcmp(data, "OggS", 4))
	{
		if (!unsupported_music_logged)
		{
			unsupported_music_logged = 1;
			I_OutputMsg("I_LoadSong: only OGG music is supported on PS3\n");
		}
		return false;
	}
	I_lock_mutex(&decoder_mutex);
	music_str->data = (const UINT8 *)data;
	music_str->length = length;
	music_str->position = 0;
	if (ov_open_callbacks(music_str, music_dec, NULL, 0, ps3_ogg_callbacks) != 0)
	{
		music_str->data = NULL;
		I_unlock_mutex(decoder_mutex);
		if (!unsupported_music_logged)
		{
			unsupported_music_logged = 1;
			I_OutputMsg("I_LoadSong: invalid OGG stream\n");
		}
		return false;
	}
	music_decoder_open = 1;
	info = ov_info(music_dec, -1);
	links = ov_streams(music_dec);
	if (!info || info->channels < 1 || info->channels > 2 || info->rate <= 0
		|| info->rate > PS3_MUSIC_RATE_LIMIT || ov_pcm_total(music_dec, -1) <= 0 || links < 1)
		goto invalid;
	for (link = 0; link < links; link++)
	{
		vorbis_info *part = ov_info(music_dec, (int)link);
		if (!part || part->channels != info->channels || part->rate != info->rate)
			goto invalid;
	}
	music_source_channels = (UINT8)info->channels;
	music_source_rate = (UINT32)info->rate;
	music_source_step = (UINT32)(((UINT64)music_source_rate << 16) / PS3_AUDIO_RATE);
	PS3_ResetMusicSource();
	PS3_ParseLoopComments(music_dec, &music_loop_point_ms, &music_loop_sample);
	music_loaded = 1;
	music_playing = 0;
	song_paused = 0;
	music_looping = 0;
	music_start_ms = 0;
	PS3_MusicClearLocked();
	PS3_PublishMusicFlags();
	I_unlock_mutex(decoder_mutex);
	I_SetInternalMusicVolume(100);
	return true;

invalid:
	ov_clear(music_dec);
	music_decoder_open = 0;
	music_str->data = NULL;
	I_unlock_mutex(decoder_mutex);
	if (!unsupported_music_logged)
	{
		unsupported_music_logged = 1;
		I_OutputMsg("I_LoadSong: unsupported OGG layout\n");
	}
	return false;
}

boolean I_LoadSongLump(lumpnum_t lumpnum)
{
	UINT16 wad = WADFILENUM(lumpnum);
	UINT16 lump = LUMPNUM(lumpnum);
	const lumpinfo_t *l;
	ps3_music_req_t req;
	if (!sound_started || !decode_thread_created)
		return false;
	if (wad >= numwadfiles || !wadfiles[wad] || lump >= wadfiles[wad]->numlumps)
		return false;
	l = &wadfiles[wad]->lumpinfo[lump];
	if (l->compression != CM_NOCOMPRESSION || !l->size || l->size != (size_t)l->disksize)
		return false;
	if (strlen(wadfiles[wad]->filename) >= PS3_JOB_PATH)
		return false;
	strcpy(req.path, wadfiles[wad]->filename);
	req.position = l->position;
	req.size = l->size;
	if (music_loaded)
		I_UnloadSong();
	I_lock_mutex(&decoder_mutex);
	req.id = ++music_request_id;
	music_request = req;
	music_request_pending = 1;
	music_loading = 1;
	music_loaded = 1;
	music_playing = 0;
	song_paused = 0;
	music_looping = 0;
	music_start_ms = 0;
	music_pending_play = 0;
	music_pending_looping = 0;
	music_pending_position_ms = 0;
	music_pending_loop_set = 0;
	music_pending_loop_ms = 0;
	music_seek_pending = 0;
	PS3_MusicClearLocked();
	PS3_PublishMusicFlags();
	I_unlock_mutex(decoder_mutex);
	I_SetInternalMusicVolume(100);
	return true;
}

void I_UnloadSong(void)
{
	I_StopSong();
	I_lock_mutex(&decoder_mutex);
	PS3_CancelLoadLocked();
	if (music_decoder_open)
	{
		ov_clear(music_dec);
		music_decoder_open = 0;
	}
	music_loaded = 0;
	music_str->data = NULL;
	PS3_MusicRetireLocked(&music_active_buf);
	PS3_ResetMusicSource();
	I_unlock_mutex(decoder_mutex);
}

boolean I_PlaySong(boolean looping)
{
	boolean ok = false;
	I_lock_mutex(&decoder_mutex);
	if (music_loading)
	{
		music_pending_play = 1;
		music_pending_looping = looping;
		music_pending_position_ms = 0;
		ok = true;
	}
	else if (music_decoder_open)
	{
		// Rewinding goes through the decode thread's seek request, not a seek on the main thread.
		PS3_ResetMusicSource();
		PS3_MusicClearLocked();
		music_seek_ms = 0;
		music_seek_pending = 1;
		music_start_ms = 0;
		music_looping = looping;
		music_playing = 1;
		song_paused = 0;
		PS3_PublishMusicFlags();
		ok = true;
	}
	I_unlock_mutex(decoder_mutex);
	return ok;
}

void I_StopSong(void)
{
	I_StopFadingSong();
	I_lock_mutex(&decoder_mutex);
	music_playing = 0;
	song_paused = 0;
	music_looping = 0;
	music_start_ms = 0;
	PS3_CancelLoadLocked();
	PS3_MusicClearLocked();
	PS3_ResetMusicSource();
	PS3_PublishMusicFlags();
	I_unlock_mutex(decoder_mutex);
	I_SetInternalMusicVolume(100);
}

void I_PauseSong(void)
{
	I_lock_mutex(&decoder_mutex);
	song_paused = 1;
	PS3_PublishMusicFlags();
	I_unlock_mutex(decoder_mutex);
}

void I_ResumeSong(void)
{
	I_lock_mutex(&decoder_mutex);
	song_paused = 0;
	PS3_PublishMusicFlags();
	I_unlock_mutex(decoder_mutex);
}

void I_SetMusicVolume(UINT8 volume)
{
	I_lock_mutex(&decoder_mutex);
	music_volume = volume;
	PS3_PublishMusicFlags();
	I_unlock_mutex(decoder_mutex);
}

boolean I_SetSongTrack(INT32 track)
{
	(void)track;
	return false;
}

void I_SetInternalMusicVolume(UINT8 volume)
{
	spumix_cmd_t cmd;
	if (volume > 100)
		volume = 100;
	ppe_internal_volume = volume;
	memset(&cmd, 0, sizeof(cmd));
	cmd.type = SPUMIX_CMD_SET_VOLUME;
	cmd.left_gain = volume;
	PS3_PushCmd(&cmd);
}

void I_StopFadingSong(void)
{
	spumix_cmd_t cmd;
	// Keep the level the SPU reached so a later query matches the SDL build.
	if (fade_running)
		ppe_internal_volume = (UINT8)PS3_Audio_Status()->internal_volume;
	fade_waiting = 0;
	fade_running = 0;
	fade_callback = NULL;
	memset(&cmd, 0, sizeof(cmd));
	cmd.type = SPUMIX_CMD_STOP_FADE;
	PS3_PushCmd(&cmd);
}

boolean I_FadeSongFromVolume(UINT8 target_volume, UINT8 source_volume, UINT32 ms, void (*callback)(void))
{
	UINT32 remainder;
	UINT64 duration_frames;
	UINT32 frames;
	spumix_cmd_t cmd;
	INT32 delta;
	if (source_volume > 100) source_volume = 100;
	if (target_volume > 100) target_volume = 100;
	delta = (INT32)target_volume - source_volume;
	I_StopFadingSong();
	if (!ms || !delta)
	{
		I_SetInternalMusicVolume(delta ? target_volume : source_volume);
		if (callback)
			callback();
		return true;
	}
	remainder = ms % 10;
	if (remainder > 5)
		ms = ms > UINT32_MAX - (10 - remainder) ? UINT32_MAX : ms + 10 - remainder;
	else
		ms -= remainder;
	if (!ms)
	{
		I_SetInternalMusicVolume(target_volume);
		if (callback)
			callback();
		return true;
	}
	duration_frames = (UINT64)ms * (PS3_AUDIO_RATE / 1000);
	frames = duration_frames > UINT32_MAX ? UINT32_MAX : (UINT32)duration_frames;
	if (!frames)
		frames = 1;
	fade_id++;
	memset(&cmd, 0, sizeof(cmd));
	cmd.type = SPUMIX_CMD_FADE;
	cmd.left_gain = source_volume;
	cmd.right_gain = target_volume;
	cmd.frames = frames;
	cmd.step = fade_id;
	PS3_PushCmd(&cmd);
	fade_callback = callback;
	fade_waiting = 1;
	fade_running = 1;
	ppe_internal_volume = target_volume;
	return true;
}

static UINT8 PS3_GetInternalMusicVolume(void)
{
	if (fade_running)
		return (UINT8)PS3_Audio_Status()->internal_volume;
	return ppe_internal_volume;
}

boolean I_FadeSong(UINT8 target_volume, UINT32 ms, void (*callback)(void))
{
	return I_FadeSongFromVolume(target_volume, PS3_GetInternalMusicVolume(), ms, callback);
}

boolean I_FadeOutStopSong(UINT32 ms)
{
	return I_FadeSongFromVolume(0, PS3_GetInternalMusicVolume(), ms, I_StopSong);
}

boolean I_FadeInPlaySong(UINT32 ms, boolean looping)
{
	if (!I_PlaySong(looping))
		return false;
	return I_FadeSongFromVolume(100, 0, ms, NULL);
}
