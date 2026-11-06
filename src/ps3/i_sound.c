#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

#define PS3_SFX_CHANNELS 256
#define PS3_MUSIC_FIFO_FRAMES 72000
#define PS3_MUSIC_SOURCE_FRAMES 8192
#define PS3_MUSIC_DECODE_FRAMES 4096
#define PS3_MUSIC_OUTPUT_FRAMES 1024
#define PS3_MUSIC_FIFO_LOW_FRAMES 4800
#define PS3_MUSIC_FILL_STEP_FRAMES 2400
#define PS3_MUSIC_RATE_LIMIT 384000

typedef struct ps3_sfx_s
{
	UINT32 rate;
	UINT32 frames;
	UINT8 channels;
	INT16 samples[];
} ps3_sfx_t;

typedef struct ps3_sfx_channel_s
{
	ps3_sfx_t *sfx;
	UINT32 frame;
	UINT32 fraction;
	UINT32 step;
	UINT8 volume;
	UINT8 left;
	UINT8 right;
	UINT8 active;
} ps3_sfx_channel_t;

typedef struct ps3_memory_stream_s
{
	const UINT8 *data;
	size_t length;
	size_t position;
} ps3_memory_stream_t;

static I_mutex channel_mutex;
UINT8 sound_started = false;
static ps3_sfx_channel_t sfx_channels[PS3_SFX_CHANNELS];
static UINT8 sfx_volume;
static UINT8 music_volume;
static UINT8 internal_volume = 100;
static volatile UINT8 music_loaded;
static volatile UINT8 music_playing;
static volatile UINT8 song_paused;
static volatile UINT8 music_fifo_eof;
static UINT8 music_looping;
static UINT8 music_decoder_open;
static UINT8 music_source_eof;
static UINT8 music_source_channels;
static UINT32 music_source_rate;
static UINT32 music_source_count;
static UINT32 music_source_position;
static UINT32 music_source_fraction;
static UINT32 music_source_step;
static UINT32 music_loop_point_ms;
static ogg_int64_t music_loop_sample;
static OggVorbis_File music_decoder;
static ps3_memory_stream_t music_stream;
static INT16 music_source_buffer[PS3_MUSIC_SOURCE_FRAMES * 2];
static INT16 music_decode_buffer[PS3_MUSIC_DECODE_FRAMES * 2];
static INT16 music_output_buffer[PS3_MUSIC_OUTPUT_FRAMES * 2];
static INT16 music_fifo[PS3_MUSIC_FIFO_FRAMES * 2];
static volatile UINT32 music_fifo_read;
static volatile UINT32 music_fifo_write;
static UINT32 music_fill_read;
static UINT32 music_start_ms;
static UINT8 fade_active;
static UINT8 fade_done;
static UINT8 fade_source;
static UINT8 fade_target;
static UINT32 fade_duration_frames;
static UINT32 fade_elapsed_frames;
static void (*fade_callback)(void);
static UINT8 unknown_sfx_logged;
static UINT8 unsupported_music_logged;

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

static ps3_sfx_t *PS3_AllocSfx(UINT32 rate, UINT32 frames, UINT8 channels)
{
	size_t samples;
	size_t bytes;
	ps3_sfx_t *sfx;
	if (!rate || rate > PS3_MUSIC_RATE_LIMIT || !frames || (channels != 1 && channels != 2))
		return NULL;
	if ((size_t)frames > (SIZE_MAX - sizeof(*sfx)) / (channels * sizeof(INT16)))
		return NULL;
	samples = (size_t)frames * channels;
	bytes = sizeof(*sfx) + samples * sizeof(INT16);
	sfx = Z_Malloc(bytes, PU_SOUND, NULL);
	if (!sfx)
		return NULL;
	sfx->rate = rate;
	sfx->frames = frames;
	sfx->channels = channels;
	return sfx;
}

static ps3_sfx_t *PS3_LoadDmxSfx(const UINT8 *data, size_t length)
{
	UINT8 *cursor = (UINT8 *)data;
	UINT16 version, rate;
	UINT32 frames, i;
	ps3_sfx_t *sfx;
	if (length < 8)
		return NULL;
	version = READUINT16(cursor);
	rate = READUINT16(cursor);
	frames = READUINT32(cursor);
	if (version != 3 || !rate || frames > length - 8)
		return NULL;
	sfx = PS3_AllocSfx(rate, frames, 1);
	if (!sfx)
		return NULL;
	for (i = 0; i < frames; i++)
		sfx->samples[i] = (INT16)(((INT32)data[8 + i] - 128) * 256);
	return sfx;
}

static ps3_sfx_t *PS3_LoadWaveSfx(const UINT8 *data, size_t length)
{
	const UINT8 *format = NULL;
	const UINT8 *samples = NULL;
	UINT32 format_size = 0, sample_size = 0;
	UINT32 rate = 0;
	UINT16 encoding = 0, channels = 0, bits = 0, block_align = 0;
	size_t cursor = 12;
	UINT32 frames, frame, channel;
	ps3_sfx_t *sfx;
	if (length < 12 || memcmp(data, "RIFF", 4) || memcmp(data + 8, "WAVE", 4))
		return NULL;
	while (cursor + 8 <= length)
	{
		UINT32 chunk_size = PS3_ReadLE32(data + cursor + 4);
		size_t payload = cursor + 8;
		if (chunk_size > length - payload)
			return NULL;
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
		return NULL;
	encoding = PS3_ReadLE16(format);
	channels = PS3_ReadLE16(format + 2);
	rate = PS3_ReadLE32(format + 4);
	block_align = PS3_ReadLE16(format + 12);
	bits = PS3_ReadLE16(format + 14);
	if (encoding != 1 || (channels != 1 && channels != 2)
		|| (bits != 8 && bits != 16) || !rate
		|| block_align != channels * (bits / 8) || sample_size % block_align)
		return NULL;
	frames = sample_size / block_align;
	sfx = PS3_AllocSfx(rate, frames, (UINT8)channels);
	if (!sfx)
		return NULL;
	for (frame = 0; frame < frames; frame++)
		for (channel = 0; channel < channels; channel++)
		{
			size_t sample = (size_t)frame * block_align + channel * (bits / 8);
			if (bits == 8)
				sfx->samples[(size_t)frame * channels + channel] = (INT16)(((INT32)samples[sample] - 128) * 256);
			else
				sfx->samples[(size_t)frame * channels + channel] = (INT16)PS3_ReadLE16(samples + sample);
		}
	return sfx;
}

static ps3_sfx_t *PS3_LoadOggSfx(const UINT8 *data, size_t length)
{
	ps3_memory_stream_t stream;
	OggVorbis_File decoder;
	vorbis_info *info;
	ogg_int64_t total_frames;
	ps3_sfx_t *sfx;
	UINT32 written = 0;
	long links;
	long link;
	INT32 bitstream = 0;
	int bytes;
	stream.data = data;
	stream.length = length;
	stream.position = 0;
	if (ov_open_callbacks(&stream, &decoder, NULL, 0, ps3_ogg_callbacks) != 0)
		return NULL;
	info = ov_info(&decoder, -1);
	total_frames = ov_pcm_total(&decoder, -1);
	links = ov_streams(&decoder);
	if (!info || total_frames <= 0 || total_frames > UINT32_MAX
		|| info->channels < 1 || info->channels > 2 || info->rate <= 0
		|| info->rate > PS3_MUSIC_RATE_LIMIT || links < 1)
	{
		ov_clear(&decoder);
		return NULL;
	}
	for (link = 0; link < links; link++)
	{
		vorbis_info *part = ov_info(&decoder, (int)link);
		if (!part || part->channels != info->channels || part->rate != info->rate)
		{
			ov_clear(&decoder);
			return NULL;
		}
	}
	sfx = PS3_AllocSfx((UINT32)info->rate, (UINT32)total_frames, (UINT8)info->channels);
	if (!sfx)
	{
		ov_clear(&decoder);
		return NULL;
	}
	while (written < sfx->frames)
	{
		size_t remaining = (size_t)(sfx->frames - written) * sfx->channels * sizeof(INT16);
		int request = remaining > INT_MAX ? INT_MAX : (int)remaining;
		bytes = ov_read(&decoder, (char *)(sfx->samples + (size_t)written * sfx->channels),
			request, 1, 2, 1, &bitstream);
		if (bytes <= 0)
			break;
		written += (UINT32)(bytes / (sfx->channels * sizeof(INT16)));
	}
	ov_clear(&decoder);
	if (written != sfx->frames)
	{
		Z_Free(sfx);
		return NULL;
	}
	return sfx;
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
	length = W_LumpLength(sfxinfo->lumpnum);
	sfxinfo->length = length;
	lump = W_CacheLumpNum(sfxinfo->lumpnum, PU_SOUND);
	if (!lump)
		return NULL;
	if (length >= 8)
		sfx = PS3_LoadDmxSfx(lump, length);
	if (!sfx && length >= 12)
		sfx = PS3_LoadWaveSfx(lump, length);
	if (!sfx && length >= 4 && !memcmp(lump, "OggS", 4))
		sfx = PS3_LoadOggSfx(lump, length);
	Z_Free(lump);
	if (!sfx && !unknown_sfx_logged)
	{
		unknown_sfx_logged = 1;
		I_OutputMsg("I_GetSfx: unsupported sound format for %s\n", sfxinfo->name ? sfxinfo->name : "(unnamed)");
	}
	return sfx;
}

void I_FreeSfx(sfxinfo_t *sfxinfo)
{
	INT32 i;
	if (!sfxinfo)
		return;
	I_lock_mutex(&channel_mutex);
	for (i = 0; i < PS3_SFX_CHANNELS; i++)
		if (sfx_channels[i].sfx == (ps3_sfx_t *)sfxinfo->data)
			memset(&sfx_channels[i], 0, sizeof(sfx_channels[i]));
	if (sfxinfo->data)
		Z_Free(sfxinfo->data);
	sfxinfo->data = NULL;
	sfxinfo->lumpnum = LUMPERROR;
	I_unlock_mutex(channel_mutex);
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

INT32 I_StartSound(sfxenum_t id, UINT8 volume, UINT8 separation, UINT8 pitch, UINT8 priority, INT32 channel)
{
	ps3_sfx_t *sfx;
	ps3_sfx_channel_t *voice;
	UINT32 scaled_volume;
	(void)pitch;
	(void)priority;
	if (channel < 0 || channel >= PS3_SFX_CHANNELS || id < 0 || id >= NUMSFX)
		return -1;
	sfx = S_sfx[id].data;
	if (!sfx || !sfx->frames || !sfx->rate)
		return -1;
	scaled_volume = (((UINT32)volume + 1) * sfx_volume) / 62;
	I_lock_mutex(&channel_mutex);
	voice = &sfx_channels[channel];
	voice->sfx = sfx;
	voice->frame = 0;
	voice->fraction = 0;
	voice->step = (UINT32)(((UINT64)sfx->rate << 16) / PS3_AUDIO_RATE);
	if (!voice->step)
		voice->step = 1;
	voice->volume = (UINT8)(scaled_volume > 128 ? 128 : scaled_volume);
	voice->left = PS3_PanLeft(separation);
	voice->right = PS3_PanRight(separation);
	voice->active = 1;
	I_unlock_mutex(channel_mutex);
	return channel;
}

void I_StopSound(INT32 handle)
{
	if (handle < 0 || handle >= PS3_SFX_CHANNELS)
		return;
	I_lock_mutex(&channel_mutex);
	sfx_channels[handle].active = 0;
	I_unlock_mutex(channel_mutex);
}

boolean I_SoundIsPlaying(INT32 handle)
{
	boolean playing;
	if (handle < 0 || handle >= PS3_SFX_CHANNELS)
		return false;
	I_lock_mutex(&channel_mutex);
	playing = sfx_channels[handle].active;
	I_unlock_mutex(channel_mutex);
	return playing;
}

void I_UpdateSoundParams(INT32 handle, UINT8 volume, UINT8 separation, UINT8 pitch)
{
	UINT32 scaled_volume;
	(void)pitch;
	if (handle < 0 || handle >= PS3_SFX_CHANNELS)
		return;
	scaled_volume = (((UINT32)volume + 1) * sfx_volume) / 62;
	I_lock_mutex(&channel_mutex);
	sfx_channels[handle].volume = (UINT8)(scaled_volume > 128 ? 128 : scaled_volume);
	sfx_channels[handle].left = PS3_PanLeft(separation);
	sfx_channels[handle].right = PS3_PanRight(separation);
	I_unlock_mutex(channel_mutex);
}

void I_SetSfxVolume(UINT8 volume)
{
	I_lock_mutex(&channel_mutex);
	sfx_volume = volume;
	I_unlock_mutex(channel_mutex);
}

// A 15-bit weight keeps the product in 32 bits: |65535 * 32767| < 2^31.
static INT32 PS3_Interpolate(INT16 a, INT16 b, UINT32 fraction)
{
	return (INT32)a + ((((INT32)b - a) * (INT32)(fraction >> 1)) >> 15);
}

// Voice state stays in locals: mix[] stores may alias the voice fields, and a
// store/reload of the same field each sample is a load-hit-store stall on the PPE.
static void PS3_MixSfx(INT32 *mix, UINT32 frames)
{
	INT32 channel;
	for (channel = 0; channel < PS3_SFX_CHANNELS; channel++)
	{
		ps3_sfx_channel_t *voice = &sfx_channels[channel];
		const ps3_sfx_t *sfx = voice->sfx;
		const INT16 *samples;
		UINT32 position, fraction, step, total, frame;
		INT32 left_gain, right_gain;
		if (!voice->active || !sfx)
			continue;
		samples = sfx->samples;
		position = voice->frame;
		fraction = voice->fraction;
		step = voice->step;
		total = sfx->frames;
		// volume/128 * pan/255 as one 16.16 gain; at most 65536, so sample * gain fits INT32.
		left_gain = (INT32)(((UINT32)voice->volume * voice->left << 16) / (128 * 255));
		right_gain = (INT32)(((UINT32)voice->volume * voice->right << 16) / (128 * 255));
		if (sfx->channels == 1)
		{
			for (frame = 0; frame < frames && position < total; frame++)
			{
				UINT32 next = position + 1 < total ? position + 1 : position;
				INT32 sample = PS3_Interpolate(samples[position], samples[next], fraction);
				INT32 mixed_left = mix[frame * 2], mixed_right = mix[frame * 2 + 1];
				mix[frame * 2] = mixed_left + ((sample * left_gain) >> 16);
				mix[frame * 2 + 1] = mixed_right + ((sample * right_gain) >> 16);
				fraction += step;
				position += fraction >> 16;
				fraction &= 0xffff;
			}
		}
		else
		{
			for (frame = 0; frame < frames && position < total; frame++)
			{
				UINT32 next = position + 1 < total ? position + 1 : position;
				INT32 left = PS3_Interpolate(samples[position * 2], samples[next * 2], fraction);
				INT32 right = PS3_Interpolate(samples[position * 2 + 1], samples[next * 2 + 1], fraction);
				INT32 mixed_left = mix[frame * 2], mixed_right = mix[frame * 2 + 1];
				mix[frame * 2] = mixed_left + ((left * left_gain) >> 16);
				mix[frame * 2 + 1] = mixed_right + ((right * right_gain) >> 16);
				fraction += step;
				position += fraction >> 16;
				fraction &= 0xffff;
			}
		}
		voice->frame = position;
		voice->fraction = fraction;
		if (position >= total)
			voice->active = 0;
	}
}

static UINT8 PS3_FadeVolume(void)
{
	INT32 delta;
	if (!fade_active)
		return internal_volume;
	if (song_paused)
		return internal_volume;
	if (fade_elapsed_frames < fade_duration_frames)
		fade_elapsed_frames++;
	delta = (INT32)fade_target - fade_source;
	if (fade_elapsed_frames >= fade_duration_frames)
	{
		internal_volume = fade_target;
		fade_active = 0;
		fade_done = 1;
	}
	else
		internal_volume = (UINT8)((INT32)fade_source + (INT64)delta * fade_elapsed_frames / fade_duration_frames);
	return internal_volume;
}

static void PS3_MixMusic(INT32 *mix, UINT32 frames)
{
	UINT32 read = music_fifo_read;
	UINT32 write = music_fifo_write;
	UINT32 available;
	UINT32 consumed = 0;
	UINT32 frame;
	__sync_synchronize();
	available = write - read;
	for (frame = 0; frame < frames; frame++)
	{
		UINT8 current_internal = PS3_FadeVolume();
		if (music_playing && !song_paused && consumed < available)
		{
			UINT32 index = (read + consumed) % PS3_MUSIC_FIFO_FRAMES;
			UINT32 volume = ((UINT32)music_volume * 128 / 31) * current_internal / 100;
			mix[frame * 2] += music_fifo[index * 2] * (INT32)volume / 128;
			mix[frame * 2 + 1] += music_fifo[index * 2 + 1] * (INT32)volume / 128;
			consumed++;
		}
	}
	__sync_synchronize();
	music_fifo_read = read + consumed;
	if (music_fifo_eof && music_fifo_read == music_fifo_write)
		music_playing = 0;
}

void PS3_Sound_MixBlock(INT16 *stereo, UINT32 frames)
{
	INT32 mix[PS3_AUDIO_BLOCK_FRAMES * 2];
	UINT32 i;
	if (!stereo || frames > PS3_AUDIO_BLOCK_FRAMES)
		return;
	memset(mix, 0, frames * 2 * sizeof(*mix));
	I_lock_mutex(&channel_mutex);
	PS3_MixSfx(mix, frames);
	PS3_MixMusic(mix, frames);
	I_unlock_mutex(channel_mutex);
	for (i = 0; i < frames * 2; i++)
	{
		if (mix[i] > INT16_MAX)
			mix[i] = INT16_MAX;
		else if (mix[i] < INT16_MIN)
			mix[i] = INT16_MIN;
		stereo[i] = (INT16)mix[i];
	}
}

static void PS3_ResetMusicSource(void)
{
	music_source_eof = 0;
	music_source_count = 0;
	music_source_position = 0;
	music_source_fraction = 0;
	memset(music_source_buffer, 0, sizeof(music_source_buffer));
}

static void PS3_ClearMusicFifoLocked(void)
{
	music_fifo_read = 0;
	music_fifo_write = 0;
	music_fifo_eof = 0;
	music_fill_read = 0;
	__sync_synchronize();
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
		bytes = ov_read(&music_decoder, (char *)music_decode_buffer,
			(int)(available * music_source_channels * sizeof(INT16)), 1, 2, 1, &bitstream);
		if (bytes != 0)
			break;
		if (music_looping && !loop_retry)
		{
			ogg_int64_t total = ov_pcm_total(&music_decoder, -1);
			ogg_int64_t target = music_loop_sample;
			if (target < 0 || target >= total)
				target = 0;
			if (total > 0 && ov_pcm_seek(&music_decoder, target) == 0)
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
		if (!unsupported_music_logged)
		{
			unsupported_music_logged = 1;
			I_OutputMsg("I_UpdateSound: OGG decoder reported a stream error (%d)\n", bytes);
		}
		return false;
	}
	info = ov_info(&music_decoder, bitstream);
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

// Decoding is limited per call so a song start or seek does not decode the whole
// 1.5 s FIFO in one frame; below the low mark it tops up enough to never underrun.
static void PS3_FillMusicFifo(void)
{
	UINT32 budget = 0;
	boolean budget_set = false;
	for (;;)
	{
		UINT32 available;
		UINT32 read;
		UINT32 write;
		UINT32 requested;
		UINT32 produced;
		UINT32 i;
		boolean reached_end;
		I_lock_mutex(&channel_mutex);
		if (!music_playing || song_paused || music_fifo_eof)
		{
			I_unlock_mutex(channel_mutex);
			return;
		}
		read = music_fifo_read;
		write = music_fifo_write;
		available = PS3_MUSIC_FIFO_FRAMES - (write - read);
		I_unlock_mutex(channel_mutex);
		if (!budget_set)
		{
			UINT32 filled = write - read;
			UINT32 consumed = read - music_fill_read;
			music_fill_read = read;
			if (consumed > PS3_MUSIC_FIFO_FRAMES)
				consumed = PS3_MUSIC_FIFO_FRAMES;
			// Replace what the mixer used plus one step, so the FIFO grows at any frame rate.
			budget = consumed + PS3_MUSIC_FILL_STEP_FRAMES;
			if (filled < PS3_MUSIC_FIFO_LOW_FRAMES)
				budget += PS3_MUSIC_FIFO_LOW_FRAMES - filled;
			budget_set = true;
		}
		if (available > budget)
			available = budget;
		if (!available)
			return;
		requested = available < PS3_MUSIC_OUTPUT_FRAMES ? available : PS3_MUSIC_OUTPUT_FRAMES;
		produced = PS3_MusicDecodeFrames(music_output_buffer, requested);
		reached_end = music_source_eof && (produced < requested
			&& music_source_position >= music_source_count);
		if (!produced && music_source_eof)
			reached_end = true;
		I_lock_mutex(&channel_mutex);
		read = music_fifo_read;
		write = music_fifo_write;
		available = PS3_MUSIC_FIFO_FRAMES - (write - read);
		if (produced > available)
			produced = available;
		for (i = 0; i < produced; i++)
		{
			UINT32 index = (write + i) % PS3_MUSIC_FIFO_FRAMES;
			music_fifo[index * 2] = music_output_buffer[i * 2];
			music_fifo[index * 2 + 1] = music_output_buffer[i * 2 + 1];
		}
		__sync_synchronize();
		music_fifo_write = write + produced;
		if (reached_end)
			music_fifo_eof = 1;
		I_unlock_mutex(channel_mutex);
		if (reached_end || !produced)
			return;
		budget -= produced;
	}
}

void I_StartupSound(void)
{
	if (sound_started)
		return;
	memset(sfx_channels, 0, sizeof(sfx_channels));
	memset(music_fifo, 0, sizeof(music_fifo));
	sfx_volume = 0;
	music_volume = 0;
	internal_volume = 100;
	music_loaded = music_playing = song_paused = music_fifo_eof = 0;
	music_decoder_open = 0;
	music_looping = 0;
	fade_active = fade_done = 0;
	fade_callback = NULL;
	I_lock_mutex(&channel_mutex);
	PS3_ClearMusicFifoLocked();
	I_unlock_mutex(channel_mutex);
	if (!PS3_Audio_Init(PS3_Sound_MixBlock))
	{
		I_OutputMsg("I_StartupSound: PS3 audio initialization failed\n");
		return;
	}
	sound_started = true;
}

void I_ShutdownSound(void)
{
	INT32 i;
	if (!sound_started)
		return;
	sound_started = false;
	PS3_Audio_Shutdown();
	I_lock_mutex(&channel_mutex);
	for (i = 0; i < PS3_SFX_CHANNELS; i++)
		sfx_channels[i].active = 0;
	music_playing = song_paused = 0;
	PS3_ClearMusicFifoLocked();
	I_unlock_mutex(channel_mutex);
}

void I_UpdateSound(void)
{
	void (*callback)(void) = NULL;
	PS3_FillMusicFifo();
	I_lock_mutex(&channel_mutex);
	if (fade_done)
	{
		callback = fade_callback;
		fade_callback = NULL;
		fade_done = 0;
	}
	I_unlock_mutex(channel_mutex);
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
	double seconds;
	double milliseconds;
	if (!music_decoder_open)
		return 0;
	seconds = ov_time_total(&music_decoder, -1);
	if (seconds <= 0.0)
		return 0;
	milliseconds = seconds * 1000.0;
	return milliseconds > UINT32_MAX ? UINT32_MAX : (UINT32)milliseconds;
}

boolean I_SetSongLoopPoint(UINT32 looppoint)
{
	UINT32 length;
	vorbis_info *info;
	ogg_int64_t total;
	if (!music_loaded || !music_looping)
		return false;
	length = I_GetSongLength();
	if (length)
		looppoint %= length;
	info = ov_info(&music_decoder, -1);
	total = ov_pcm_total(&music_decoder, -1);
	if (!info || info->rate <= 0 || total <= 0)
		return false;
	music_loop_point_ms = looppoint;
	music_loop_sample = (ogg_int64_t)((UINT64)looppoint * (UINT32)info->rate / 1000);
	if (music_loop_sample >= total)
		music_loop_sample = 0;
	return true;
}

UINT32 I_GetSongLoopPoint(void)
{
	return music_loaded ? music_loop_point_ms : 0;
}

boolean I_SetSongPosition(UINT32 position)
{
	UINT32 length;
	vorbis_info *info;
	ogg_int64_t sample;
	if (!music_decoder_open)
		return false;
	length = I_GetSongLength();
	if (length && position >= length)
	{
		UINT32 loop_length = length > music_loop_point_ms ? length - music_loop_point_ms : 0;
		position = loop_length ? position % loop_length : 0;
	}
	info = ov_info(&music_decoder, -1);
	if (!info || info->rate <= 0)
		return false;
	sample = (ogg_int64_t)((UINT64)position * (UINT32)info->rate / 1000);
	if (ov_pcm_seek(&music_decoder, sample) != 0)
		return false;
	PS3_ResetMusicSource();
	I_lock_mutex(&channel_mutex);
	PS3_ClearMusicFifoLocked();
	music_start_ms = position;
	I_unlock_mutex(channel_mutex);
	return true;
}

// Counts audio the mixer has consumed, like the SDL build; the decoder runs up to 1.5 s ahead.
UINT32 I_GetSongPosition(void)
{
	UINT64 position;
	UINT32 length;
	if (!music_decoder_open)
		return 0;
	position = music_start_ms + (UINT64)music_fifo_read * 1000 / PS3_AUDIO_RATE;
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

static void PS3_ParseMusicComments(void)
{
	vorbis_comment *comment = ov_comment(&music_decoder, -1);
	int i;
	music_loop_point_ms = 0;
	music_loop_sample = 0;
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
			music_loop_point_ms = seconds <= 0.0 ? 0 : (UINT32)(seconds * 1000.0);
			break;
		}
		if (!strncmp(value, "LOOPMS=", 7))
		{
			long point = strtol(value + 7, NULL, 10);
			music_loop_point_ms = point > 0 ? (UINT32)point : 0;
			break;
		}
	}
	{
		vorbis_info *info = ov_info(&music_decoder, -1);
		ogg_int64_t total = ov_pcm_total(&music_decoder, -1);
		if (info && info->rate > 0 && total > 0)
		{
			music_loop_sample = (ogg_int64_t)((UINT64)music_loop_point_ms * (UINT32)info->rate / 1000);
			if (music_loop_sample >= total)
				music_loop_sample = 0;
		}
	}
}

boolean I_LoadSong(char *data, size_t length)
{
	vorbis_info *info;
	long links;
	long link;
	if (music_decoder_open)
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
	music_stream.data = (const UINT8 *)data;
	music_stream.length = length;
	music_stream.position = 0;
	if (ov_open_callbacks(&music_stream, &music_decoder, NULL, 0, ps3_ogg_callbacks) != 0)
	{
		music_stream.data = NULL;
		if (!unsupported_music_logged)
		{
			unsupported_music_logged = 1;
			I_OutputMsg("I_LoadSong: invalid OGG stream\n");
		}
		return false;
	}
	music_decoder_open = 1;
	info = ov_info(&music_decoder, -1);
	links = ov_streams(&music_decoder);
	if (!info || info->channels < 1 || info->channels > 2 || info->rate <= 0
		|| info->rate > PS3_MUSIC_RATE_LIMIT || ov_pcm_total(&music_decoder, -1) <= 0 || links < 1)
		goto invalid;
	for (link = 0; link < links; link++)
	{
		vorbis_info *part = ov_info(&music_decoder, (int)link);
		if (!part || part->channels != info->channels || part->rate != info->rate)
			goto invalid;
	}
	music_source_channels = (UINT8)info->channels;
	music_source_rate = (UINT32)info->rate;
	music_source_step = (UINT32)(((UINT64)music_source_rate << 16) / PS3_AUDIO_RATE);
	PS3_ResetMusicSource();
	PS3_ParseMusicComments();
	music_loaded = 1;
	music_playing = 0;
	song_paused = 0;
	music_looping = 0;
	internal_volume = 100;
	I_lock_mutex(&channel_mutex);
	PS3_ClearMusicFifoLocked();
	music_start_ms = 0;
	I_unlock_mutex(channel_mutex);
	return true;

invalid:
	ov_clear(&music_decoder);
	music_decoder_open = 0;
	music_stream.data = NULL;
	if (!unsupported_music_logged)
	{
		unsupported_music_logged = 1;
		I_OutputMsg("I_LoadSong: unsupported OGG layout\n");
	}
	return false;
}

void I_UnloadSong(void)
{
	I_StopSong();
	if (music_decoder_open)
	{
		ov_clear(&music_decoder);
		music_decoder_open = 0;
	}
	music_loaded = 0;
	music_stream.data = NULL;
	PS3_ResetMusicSource();
}

boolean I_PlaySong(boolean looping)
{
	if (!music_decoder_open || ov_pcm_seek(&music_decoder, 0) != 0)
		return false;
	PS3_ResetMusicSource();
	I_lock_mutex(&channel_mutex);
	PS3_ClearMusicFifoLocked();
	music_start_ms = 0;
	music_looping = looping;
	music_playing = 1;
	song_paused = 0;
	I_unlock_mutex(channel_mutex);
	return true;
}

void I_StopSong(void)
{
	I_StopFadingSong();
	I_lock_mutex(&channel_mutex);
	music_playing = 0;
	song_paused = 0;
	music_looping = 0;
	internal_volume = 100;
	fade_active = fade_done = 0;
	fade_callback = NULL;
	PS3_ClearMusicFifoLocked();
	music_start_ms = 0;
	I_unlock_mutex(channel_mutex);
	PS3_ResetMusicSource();
}

void I_PauseSong(void)
{
	I_lock_mutex(&channel_mutex);
	song_paused = 1;
	I_unlock_mutex(channel_mutex);
}

void I_ResumeSong(void)
{
	I_lock_mutex(&channel_mutex);
	song_paused = 0;
	I_unlock_mutex(channel_mutex);
}

void I_SetMusicVolume(UINT8 volume)
{
	I_lock_mutex(&channel_mutex);
	music_volume = volume;
	I_unlock_mutex(channel_mutex);
}

boolean I_SetSongTrack(INT32 track)
{
	(void)track;
	return false;
}

void I_SetInternalMusicVolume(UINT8 volume)
{
	if (volume > 100)
		volume = 100;
	I_lock_mutex(&channel_mutex);
	internal_volume = volume;
	I_unlock_mutex(channel_mutex);
}

void I_StopFadingSong(void)
{
	I_lock_mutex(&channel_mutex);
	fade_active = 0;
	fade_done = 0;
	fade_source = fade_target = 0;
	fade_duration_frames = fade_elapsed_frames = 0;
	fade_callback = NULL;
	I_unlock_mutex(channel_mutex);
}

boolean I_FadeSongFromVolume(UINT8 target_volume, UINT8 source_volume, UINT32 ms, void (*callback)(void))
{
	UINT32 remainder;
	UINT64 duration_frames;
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
	I_lock_mutex(&channel_mutex);
	internal_volume = source_volume;
	fade_source = source_volume;
	fade_target = target_volume;
	duration_frames = (UINT64)ms * (PS3_AUDIO_RATE / 1000);
	fade_duration_frames = duration_frames > UINT32_MAX ? UINT32_MAX : (UINT32)duration_frames;
	if (!fade_duration_frames)
		fade_duration_frames = 1;
	fade_elapsed_frames = 0;
	fade_callback = callback;
	fade_active = 1;
	fade_done = 0;
	I_unlock_mutex(channel_mutex);
	return true;
}

static UINT8 PS3_GetInternalMusicVolume(void)
{
	UINT8 volume;
	I_lock_mutex(&channel_mutex);
	volume = internal_volume;
	I_unlock_mutex(channel_mutex);
	return volume;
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
