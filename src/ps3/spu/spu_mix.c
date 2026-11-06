/* SPU audio mixer: mixes SFX voices and the music FIFO into float32 blocks.
 * Protocol and layout: spu_mix_shared.h. Mixing math mirrors src/ps3/i_sound.c. */

#include <stdint.h>
#include <string.h>
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <sys/spu_thread.h>
#include "spu_mix_shared.h"

#define TAG_CTRL        0
#define TAG_CMD         1
#define TAG_DATA        2
#define TAG_OUT         3
#define TAG_STATUS      4

#define CMD_CHUNK       512                 /* 512 * 32 B stays under the 16 KB DMA limit */
#define SFX_WIN_BYTES   8320                /* worst case at SPUMIX_MAX_STEP is 8224 B */
#define MUSIC_WIN_BYTES 1056                /* 256 frames * 4 B plus alignment slack */
#define DEC_WAIT_TICKS  8000u               /* 100 us at the 79.8 MHz timebase */
#define DEC_SPIN_LIMIT  200000u             /* bounds the wait if the decrementer is stopped */

typedef struct {
    uint64_t samples_ea;
    uint32_t frames;
    uint32_t step;
    int32_t  left_gain;
    int32_t  right_gain;
    uint32_t position;
    uint32_t fraction;
    uint8_t  channels;
    uint8_t  active;
} spumix_voice_t;

static spumix_ctrl_t   ctrl   __attribute__((aligned(128)));
static spumix_status_t status __attribute__((aligned(128)));
static spumix_cmd_t    cmd_buf[CMD_CHUNK] __attribute__((aligned(128)));
static spumix_voice_t  voices[SPUMIX_VOICES];
static uint8_t         sfx_win[SFX_WIN_BYTES] __attribute__((aligned(128)));
static uint8_t         music_win[2][MUSIC_WIN_BYTES] __attribute__((aligned(128)));
static int32_t         mix[SPUMIX_BLOCK_FRAMES * 2] __attribute__((aligned(128)));
static float           out_block[SPUMIX_BLOCK_FRAMES * 2] __attribute__((aligned(128)));

static uint64_t cmd_ea, out_ea, music_ea, status_ea, ctrl_ea;
static uint32_t music_gen, music_read;
static uint32_t internal_volume;
static uint32_t fade_source, fade_target, fade_duration, fade_elapsed, fade_id;
static uint32_t fade_active;

static void dma_get(void *ls, uint64_t ea, uint32_t size, uint32_t tag)
{
    mfc_get(ls, ea, size, tag, 0, 0);
    mfc_write_tag_mask(1u << tag);
    mfc_read_tag_status_all();
}

/* Returns the LS address of the first wanted byte; ea is rounded down to 16 B. */
static const uint8_t *fetch(uint8_t *buf, uint32_t cap, uint64_t ea, uint32_t bytes)
{
    uint32_t off = (uint32_t)ea & 15u;
    uint32_t size = (off + bytes + 15u) & ~15u;
    if (size > cap)
        return 0;
    dma_get(buf, ea - off, size, TAG_DATA);
    return buf + off;
}

static uint32_t clamp100(int32_t x)
{
    return x < 0 ? 0 : (x > 100 ? 100 : (uint32_t)x);
}

static void wait_100us(void)
{
    uint32_t start = spu_readch(SPU_RdDec);
    uint32_t spins = 0;
    while (start - spu_readch(SPU_RdDec) < DEC_WAIT_TICKS && spins < DEC_SPIN_LIMIT)
        spins++;
}

static void apply_cmd(const spumix_cmd_t *c)
{
    uint32_t v = c->voice;
    uint32_t i;
    spumix_voice_t *vc;

    switch (c->type) {
    case SPUMIX_CMD_START:
        if (v >= SPUMIX_VOICES || (c->channels != 1 && c->channels != 2) || c->frames == 0
            || c->samples_ea == 0 || c->step == 0 || c->step > SPUMIX_MAX_STEP)
            break;
        vc = &voices[v];
        vc->samples_ea = c->samples_ea;
        vc->frames = c->frames;
        vc->step = c->step;
        vc->left_gain = c->left_gain;
        vc->right_gain = c->right_gain;
        vc->channels = c->channels;
        vc->position = 0;
        vc->fraction = 0;
        vc->active = 1;
        status.voice[v] = (uint32_t)c->seq << 16;
        break;
    case SPUMIX_CMD_STOP:
        if (v >= SPUMIX_VOICES)
            break;
        voices[v].active = 0;
        status.voice[v] |= SPUMIX_VOICE_DONE;
        break;
    case SPUMIX_CMD_PARAMS:
        if (v >= SPUMIX_VOICES)
            break;
        voices[v].left_gain = c->left_gain;
        voices[v].right_gain = c->right_gain;
        break;
    case SPUMIX_CMD_STOP_ALL:
        for (i = 0; i < SPUMIX_VOICES; i++) {
            voices[i].active = 0;
            status.voice[i] |= SPUMIX_VOICE_DONE;
        }
        break;
    case SPUMIX_CMD_FADE:
        internal_volume = clamp100(c->left_gain);
        fade_source = internal_volume;
        fade_target = clamp100(c->right_gain);
        fade_duration = c->frames ? c->frames : 1;
        fade_elapsed = 0;
        fade_id = c->step;
        fade_active = 1;
        break;
    case SPUMIX_CMD_STOP_FADE:
        fade_active = 0;
        break;
    case SPUMIX_CMD_SET_VOLUME:
        internal_volume = clamp100(c->left_gain);
        break;
    default:
        break;
    }
}

static void apply_pending(uint32_t pending)
{
    uint32_t done = 0;
    while (done < pending) {
        uint32_t idx = (status.cmd_read + done) & (SPUMIX_CMD_COUNT - 1);
        uint32_t n = pending - done;
        uint32_t i;
        if (n > CMD_CHUNK)
            n = CMD_CHUNK;
        if (n > SPUMIX_CMD_COUNT - idx)
            n = SPUMIX_CMD_COUNT - idx;
        dma_get(cmd_buf, cmd_ea + (uint64_t)idx * sizeof(spumix_cmd_t),
            n * sizeof(spumix_cmd_t), TAG_CMD);
        for (i = 0; i < n; i++)
            apply_cmd(&cmd_buf[i]);
        done += n;
    }
}

static inline int32_t interp(int32_t a, int32_t b, uint32_t fraction)
{
    return a + (((b - a) * (int32_t)(fraction >> 1)) >> 15);
}

static void mix_voice(uint32_t v)
{
    spumix_voice_t *vc = &voices[v];
    const uint32_t ch = vc->channels;
    const uint32_t total = vc->frames - vc->position;
    const uint32_t step = vc->step;
    const int32_t lg = vc->left_gain;
    const int32_t rg = vc->right_gain;
    uint32_t fraction = vc->fraction;
    uint32_t need = ((fraction + step * SPUMIX_BLOCK_FRAMES) >> 16) + 2u;
    uint32_t rel = 0;
    uint32_t f;
    const int16_t *s;
    const uint8_t *base;

    if (need > total)
        need = total;
    base = fetch(sfx_win, SFX_WIN_BYTES, vc->samples_ea + (uint64_t)vc->position * ch * 2u,
        need * ch * 2u);
    if (!base) {
        vc->active = 0;
        status.voice[v] |= SPUMIX_VOICE_DONE;
        return;
    }
    s = (const int16_t *)base;

    if (ch == 1) {
        for (f = 0; f < SPUMIX_BLOCK_FRAMES && rel < total; f++) {
            uint32_t nxt = rel + 1 < total ? rel + 1 : rel;
            int32_t sample = interp(s[rel], s[nxt], fraction);
            mix[f * 2] += (sample * lg) >> 16;
            mix[f * 2 + 1] += (sample * rg) >> 16;
            fraction += step;
            rel += fraction >> 16;
            fraction &= 0xffff;
        }
    } else {
        for (f = 0; f < SPUMIX_BLOCK_FRAMES && rel < total; f++) {
            uint32_t nxt = rel + 1 < total ? rel + 1 : rel;
            int32_t left = interp(s[rel * 2], s[nxt * 2], fraction);
            int32_t right = interp(s[rel * 2 + 1], s[nxt * 2 + 1], fraction);
            mix[f * 2] += (left * lg) >> 16;
            mix[f * 2 + 1] += (right * rg) >> 16;
            fraction += step;
            rel += fraction >> 16;
            fraction &= 0xffff;
        }
    }

    vc->position += rel;
    vc->fraction = fraction;
    if (vc->position >= vc->frames) {
        vc->active = 0;
        status.voice[v] |= SPUMIX_VOICE_DONE;
    }
}

/* Advances the fade by one frame and returns the internal volume for that frame. */
static uint32_t fade_step(void)
{
    int32_t delta;
    if (!fade_active || (ctrl.music_flags & SPUMIX_MUSIC_PAUSED))
        return internal_volume;
    if (fade_elapsed < fade_duration)
        fade_elapsed++;
    if (fade_elapsed >= fade_duration) {
        internal_volume = fade_target;
        fade_active = 0;
        status.fade_done_id = fade_id;
    } else {
        delta = (int32_t)fade_target - (int32_t)fade_source;
        internal_volume = (uint32_t)((int32_t)fade_source
            + (int64_t)delta * fade_elapsed / fade_duration);
    }
    return internal_volume;
}

static void mix_block(void)
{
    uint32_t avail = 0, n = 0, first = 0, consumed = 0, f, i;
    const int16_t *m1 = 0, *m2 = 0;

    memset(mix, 0, sizeof(mix));
    for (i = 0; i < SPUMIX_VOICES; i++)
        if (voices[i].active)
            mix_voice(i);

    if ((ctrl.music_flags & SPUMIX_MUSIC_PLAYING) && !(ctrl.music_flags & SPUMIX_MUSIC_PAUSED)) {
        avail = (uint32_t)ctrl.music_state - music_read;
        if (avail > SPUMIX_MUSIC_FRAMES)
            avail = 0;
        n = avail < SPUMIX_BLOCK_FRAMES ? avail : SPUMIX_BLOCK_FRAMES;
    }
    if (n) {
        uint32_t idx = music_read & (SPUMIX_MUSIC_FRAMES - 1);
        first = SPUMIX_MUSIC_FRAMES - idx;
        if (first > n)
            first = n;
        m1 = (const int16_t *)fetch(music_win[0], MUSIC_WIN_BYTES, music_ea + (uint64_t)idx * 4u,
            first * 4u);
        if (n > first)
            m2 = (const int16_t *)fetch(music_win[1], MUSIC_WIN_BYTES, music_ea, (n - first) * 4u);
    }

    for (f = 0; f < SPUMIX_BLOCK_FRAMES; f++) {
        uint32_t cur = fade_step();
        if (consumed < n) {
            const int16_t *src = consumed < first ? m1 + consumed * 2 : m2 + (consumed - first) * 2;
            uint32_t volume = ctrl.music_volume * cur / 100u;
            mix[f * 2] += ((int32_t)src[0] * (int32_t)volume) / 128;
            mix[f * 2 + 1] += ((int32_t)src[1] * (int32_t)volume) / 128;
            consumed++;
        }
    }
    music_read += consumed;
    status.internal_volume = internal_volume;

    for (i = 0; i < SPUMIX_BLOCK_FRAMES * 2; i++) {
        int32_t x = mix[i];
        if (x > 32767)
            x = 32767;
        else if (x < -32768)
            x = -32768;
        out_block[i] = (float)x * (1.0f / 32768.0f);
    }
}

int main(uint64_t ctrl_ea_arg, uint64_t arg1, uint64_t arg2, uint64_t arg3)
{
    (void)arg1;
    (void)arg2;
    (void)arg3;

    ctrl_ea = ctrl_ea_arg;
    dma_get(&ctrl, ctrl_ea, sizeof(ctrl), TAG_CTRL);
    cmd_ea = ctrl.cmd_ea;
    out_ea = ctrl.out_ea;
    music_ea = ctrl.music_ea;
    status_ea = ctrl.status_ea;

    memset(voices, 0, sizeof(voices));
    memset(&status, 0, sizeof(status));
    internal_volume = 100;
    status.internal_volume = 100;
    music_gen = (uint32_t)(ctrl.music_state >> 32);
    music_read = 0;
    status.music_read = (uint64_t)music_gen << 32;
    mfc_put(&status, status_ea, sizeof(status), TAG_STATUS, 0, 0);
    mfc_write_tag_mask(1u << TAG_STATUS);
    mfc_read_tag_status_all();
    spu_writech(SPU_WrDec, 0xFFFFFFFFu);

    for (;;) {
        uint32_t pending, gen, dirty = 0, mixed = 0, busy = 0;

        dma_get(&ctrl, ctrl_ea, sizeof(ctrl), TAG_CTRL);
        if (ctrl.quit) {
            status.quit_ack = 1;
            mfc_put(&status, status_ea, sizeof(status), TAG_STATUS, 0, 0);
            mfc_write_tag_mask(1u << TAG_STATUS);
            mfc_read_tag_status_all();
            spu_thread_exit(0);
        }

        pending = ctrl.cmd_write - status.cmd_read;
        if (pending > SPUMIX_CMD_COUNT) {
            status.cmd_read = ctrl.cmd_write;
            dirty = 1;
        } else if (pending) {
            apply_pending(pending);
            status.cmd_read += pending;
            dirty = 1;
            busy = 1;
        }

        gen = (uint32_t)(ctrl.music_state >> 32);
        if (gen != music_gen) {
            music_gen = gen;
            music_read = 0;
            status.music_read = (uint64_t)gen << 32;
            dirty = 1;
        }

        while ((uint32_t)(status.out_write - ctrl.out_read) < SPUMIX_KEEP_AHEAD) {
            uint32_t slot = status.out_write & (SPUMIX_OUT_BLOCKS - 1);
            mix_block();
            status.out_write++;
            status.music_read = ((uint64_t)music_gen << 32) | music_read;
            mfc_putf(out_block, out_ea + (uint64_t)slot * SPUMIX_BLOCK_BYTES,
                SPUMIX_BLOCK_BYTES, TAG_OUT, 0, 0);
            mfc_putf(&status, status_ea, sizeof(status), TAG_OUT, 0, 0);
            mfc_write_tag_mask(1u << TAG_OUT);
            mfc_read_tag_status_all();
            dirty = 0;
            mixed = 1;
        }

        if (dirty) {
            mfc_put(&status, status_ea, sizeof(status), TAG_STATUS, 0, 0);
            mfc_write_tag_mask(1u << TAG_STATUS);
            mfc_read_tag_status_all();
        }

        if (!busy && !mixed)
            wait_100us();
    }
}
