/* PPE <-> SPU audio mixer protocol. Every struct lives in main memory, 128-byte aligned.
 * Producer rule: write the data, lwsync, then publish the index. Counters run free (u32 wrap). */

#ifndef SPU_MIX_SHARED_H
#define SPU_MIX_SHARED_H

#include <stdint.h>

#define SPUMIX_RATE            48000
#define SPUMIX_BLOCK_FRAMES    256      /* one audio port block, stereo */
#define SPUMIX_BLOCK_BYTES     (SPUMIX_BLOCK_FRAMES * 2 * 4)   /* float32 stereo */
#define SPUMIX_VOICES          256
#define SPUMIX_OUT_BLOCKS      16       /* power of two */
#define SPUMIX_KEEP_AHEAD      4        /* blocks the SPU mixes ahead of the port thread */
#define SPUMIX_CMD_COUNT       1024     /* power of two */
#define SPUMIX_MUSIC_FRAMES    65536    /* int16 stereo FIFO, power of two */
#define SPUMIX_MAX_STEP        (8u << 16)  /* 384 kHz source at 48 kHz output */

/* Command types. Fields not listed for a type are ignored. */
#define SPUMIX_CMD_START       1  /* voice, samples_ea, frames, step, left/right_gain, channels, seq */
#define SPUMIX_CMD_STOP        2  /* voice */
#define SPUMIX_CMD_PARAMS      3  /* voice, left_gain, right_gain */
#define SPUMIX_CMD_STOP_ALL    4
#define SPUMIX_CMD_FADE        5  /* left_gain = source 0..100, right_gain = target 0..100, frames = duration (>= 1), step = fade id */
#define SPUMIX_CMD_STOP_FADE   6
#define SPUMIX_CMD_SET_VOLUME  7  /* left_gain = internal music volume 0..100 */

/* 32 bytes. Gains are 16.16 and at most 65536, so int16 sample * gain fits in int32. */
typedef struct {
    uint64_t samples_ea;   /* int16 frames, interleaved when channels == 2 */
    uint32_t frames;
    uint32_t step;         /* 16.16 source frames per output frame, 1..SPUMIX_MAX_STEP */
    int32_t  left_gain;
    int32_t  right_gain;
    uint16_t seq;          /* start sequence, echoed in spumix_status_t.voice[] */
    uint8_t  type;
    uint8_t  channels;     /* 1 or 2 */
    uint16_t voice;        /* 0..SPUMIX_VOICES-1 */
    uint16_t pad;
} spumix_cmd_t;

#define SPUMIX_MUSIC_PLAYING   1u
#define SPUMIX_MUSIC_PAUSED    2u

/* PPE writes, SPU reads. The *_ea fields are set once before the SPU thread starts. */
typedef struct {
    uint32_t cmd_write;     /* commands [status.cmd_read, cmd_write) are valid */
    uint32_t out_read;      /* output blocks the port thread has consumed */
    uint64_t music_state;   /* (generation << 32) | FIFO frames written; a new generation empties the FIFO */
    uint32_t music_flags;   /* SPUMIX_MUSIC_* */
    uint32_t music_volume;  /* music_volume * 128 / 31, applied before the internal (fade) volume */
    uint32_t quit;          /* nonzero: SPU sets status.quit_ack and exits */
    uint32_t pad0;
    uint64_t cmd_ea;        /* spumix_cmd_t[SPUMIX_CMD_COUNT] */
    uint64_t out_ea;        /* float[SPUMIX_OUT_BLOCKS][SPUMIX_BLOCK_FRAMES * 2] */
    uint64_t music_ea;      /* int16_t[SPUMIX_MUSIC_FRAMES * 2] */
    uint64_t status_ea;     /* spumix_status_t */
    uint8_t  pad1[64];
} __attribute__((aligned(128))) spumix_ctrl_t;

#define SPUMIX_VOICE_DONE      1u  /* voice ended or was stopped */

/* SPU writes (one DMA put), PPE reads. The SPU puts it after the output block, fenced. */
typedef struct {
    uint32_t cmd_read;
    uint32_t out_write;          /* output blocks produced */
    uint64_t music_read;         /* (generation << 32) | FIFO frames consumed in that generation */
    uint32_t internal_volume;    /* 0..100, fade applied */
    uint32_t fade_done_id;       /* id of the last fade that reached its target */
    uint32_t quit_ack;
    uint32_t pad0;
    uint8_t  pad1[96];
    uint32_t voice[SPUMIX_VOICES];  /* (seq << 16) | SPUMIX_VOICE_DONE */
} __attribute__((aligned(128))) spumix_status_t;

#endif
