#include <stdint.h>
#include <string.h>

#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <sys/spu_thread.h>

#include "spu_batch_shared.h"

#define SPUBATCH_HASH_SIZE 2048u
#define SPUBATCH_DMA_BYTES 8192u
#define SPUBATCH_VERTS_PER_CHUNK 400u
#define SPUBATCH_OUT_VERTS 336u /* 336 * 24 bytes is a multiple of 16 */
#define SPUBATCH_POLL_TICKS 160u /* about 2 us of the 80 MHz decrementer */
#define SPUBATCH_RECORD_CHUNK 64u

#define TAG_JOB 0
#define TAG_KEY 1
#define TAG_VERT0 2
#define TAG_VERT1 3
#define TAG_OUT0 4
#define TAG_OUT1 5
#define TAG_META 6
#define TAG_STATUS 7
#define TAG_IDX0 8
#define TAG_IDX1 9
#define SPUBATCH_IDX_DMA_BYTES 4096u

typedef struct {
    uint32_t verts_index;
    uint16_t num_verts;
    uint16_t class_id;
} spubatch_poly_t;

typedef struct {
    float x, y, z, u0, v0;
    uint32_t color;
} spubatch_vertex24_t;

static spubatch_job_t job __attribute__((aligned(128)));
static spubatch_status_t status __attribute__((aligned(128)));
static spubatch_key_t classes[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static spubatch_poly_t polys[SPUBATCH_MAX_POLYS] __attribute__((aligned(128)));
static uint16_t hash_table[SPUBATCH_HASH_SIZE] __attribute__((aligned(128)));
static uint32_t class_counts[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static uint32_t class_color[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static uint32_t class_prefix[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static uint32_t class_cursor[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static uint16_t class_order[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static uint32_t sorted_order[SPUBATCH_MAX_POLYS] __attribute__((aligned(128)));
static uint8_t key_window[SPUBATCH_DMA_BYTES] __attribute__((aligned(128)));
static uint8_t vert_window[2][SPUBATCH_DMA_BYTES] __attribute__((aligned(128)));
static spubatch_vertex24_t out_window[2][SPUBATCH_OUT_VERTS] __attribute__((aligned(128)));
static uint16_t idx_window[2][SPUBATCH_IDX_DMA_BYTES / 2u] __attribute__((aligned(128)));
static spubatch_record_t record_window[SPUBATCH_RECORD_CHUNK] __attribute__((aligned(128)));
static spubatch_progress_t progress __attribute__((aligned(128)));

static uint32_t num_classes;
static uint32_t polys_done, verts_done;
static uint32_t out_active, out_count, out_cursor; /* vertices in the window, bytes already sent */
static uint32_t idx_active, idx_count, idx_cursor, idx_base;
static uint32_t record_window_count;
static uint32_t records_written;

typedef char spubatch_vertex24_size_check[(sizeof(spubatch_vertex24_t) == 24) ? 1 : -1];
typedef char spubatch_poly_size_check[(sizeof(spubatch_poly_t) == 8) ? 1 : -1];

static void wait_tag(uint32_t tag)
{
    mfc_write_tag_mask(1u << tag);
    mfc_read_tag_status_all();
}

static int dma_get(uint8_t *ls, uint64_t ea, uint32_t bytes, uint32_t tag)
{
    if (!bytes || bytes > 16384u || (bytes & 15u) || (ea & 15u)
        || ((uintptr_t)ls & 15u))
        return 0;
    mfc_get(ls, ea, bytes, tag, 0, 0);
    wait_tag(tag);
    return 1;
}

static int fetch_start(uint8_t *ls, uint64_t ea, uint32_t bytes, uint32_t tag)
{
    uint32_t low = (uint32_t)ea & 15u;
    uint32_t transfer = (low + bytes + 15u) & ~15u;
    if (!bytes || transfer > SPUBATCH_DMA_BYTES || transfer > 16384u)
        return 0;
    mfc_get(ls, ea - low, transfer, tag, 0, 0);
    return 1;
}

static int dma_put(uint8_t *ls, uint64_t ea, uint32_t bytes, uint32_t tag)
{
    if (!bytes || bytes > 16384u || (bytes & 15u) || (ea & 15u)
        || ((uintptr_t)ls & 15u))
        return 0;
    mfc_put(ls, ea, bytes, tag, 0, 0);
    wait_tag(tag);
    return 1;
}

static int dma_put_order(const uint8_t *ls, uint64_t ea, uint32_t bytes)
{
    uint32_t done = 0;
    while (bytes - done >= 16u) {
        uint32_t size = bytes - done;
        if (size > SPUBATCH_DMA_BYTES)
            size = SPUBATCH_DMA_BYTES;
        size &= ~15u;
        if (!dma_put((uint8_t *)ls + done, ea + done, size, TAG_META))
            return 0;
        done += size;
    }
    while (done < bytes) {
        uint32_t remain = bytes - done;
        uint32_t size = remain >= 8u ? 8u : 4u;
        const uint8_t *source = ls + done;
        uint64_t dest = ea + done;
        if (((uintptr_t)source & (size - 1u)) || (dest & (size - 1u)))
            return 0;
        mfc_put((void *)source, dest, size, TAG_META, 0, 0);
        wait_tag(TAG_META);
        done += size;
    }
    return 1;
}

static uint32_t key_hash(const spubatch_key_t *key)
{
    uint32_t h = 2166136261u;
    h = (h ^ key->shader) * 16777619u;
    h = (h ^ key->tex) * 16777619u;
    h = (h ^ key->flags) * 16777619u;
    h = (h ^ key->poly) * 16777619u;
    h = (h ^ key->tint) * 16777619u;
    h = (h ^ key->fade) * 16777619u;
    h = (h ^ key->light) * 16777619u;
    h = (h ^ key->fade_start) * 16777619u;
    h = (h ^ key->fade_end) * 16777619u;
    return h & (SPUBATCH_HASH_SIZE - 1u);
}

static int same_class(const spubatch_key_t *a, const spubatch_key_t *b)
{
    return a->shader == b->shader && a->tex == b->tex && a->flags == b->flags
        && a->poly == b->poly && a->tint == b->tint && a->fade == b->fade
        && a->light == b->light && a->fade_start == b->fade_start
        && a->fade_end == b->fade_end;
}

static int class_less(uint16_t a_id, uint16_t b_id)
{
    const spubatch_key_t *a = &classes[a_id];
    const spubatch_key_t *b = &classes[b_id];
#define CMP_SIGNED(field) do { if (a->field != b->field) return a->field < b->field; } while (0)
#define CMP_UNSIGNED(field) do { if (a->field != b->field) return a->field < b->field; } while (0)
    CMP_SIGNED(shader_key);
    CMP_UNSIGNED(shader);
    CMP_UNSIGNED(tex);
    CMP_UNSIGNED(flags);
    CMP_UNSIGNED(poly);
    CMP_UNSIGNED(tint);
    CMP_UNSIGNED(fade);
    CMP_UNSIGNED(light);
    CMP_UNSIGNED(fade_start);
    CMP_UNSIGNED(fade_end);
#undef CMP_SIGNED
#undef CMP_UNSIGNED
    return 0;
}

/* Keeps class_order sorted as classes appear, so nothing is left to sort when the PPE waits. */
static void order_class(uint16_t id)
{
    uint32_t low = 0, high = id, i;
    while (low < high) {
        uint32_t mid = (low + high) >> 1;
        if (class_less(id, class_order[mid]))
            high = mid;
        else
            low = mid + 1u;
    }
    for (i = id; i > low; i--)
        class_order[i] = class_order[i - 1u];
    class_order[low] = id;
}

static int insert_key(uint32_t index, const spubatch_key_t *key)
{
    uint32_t slot = key_hash(key);
    uint32_t probes;
    uint32_t class_id;

    for (probes = 0; probes < SPUBATCH_HASH_SIZE; probes++) {
        uint16_t entry = hash_table[slot];
        if (!entry) {
            if (num_classes == SPUBATCH_MAX_CLASSES)
                return 0;
            class_id = num_classes++;
            classes[class_id] = *key;
            hash_table[slot] = (uint16_t)(class_id + 1u);
            class_counts[class_id] = 0;
            class_color[class_id] = (key->flags & job.flag_modulated)
                ? key->poly : job.initial_color;
            order_class((uint16_t)class_id);
            break;
        }
        class_id = (uint32_t)entry - 1u;
        if (same_class(&classes[class_id], key))
            break;
        slot = (slot + 1u) & (SPUBATCH_HASH_SIZE - 1u);
    }
    if (probes == SPUBATCH_HASH_SIZE)
        return 0;
    polys[index].verts_index = key->verts_index;
    polys[index].num_verts = key->num_verts;
    polys[index].class_id = (uint16_t)class_id;
    class_counts[class_id]++;
    return 1;
}

static int flush_vertices(uint32_t bytes)
{
    if (!bytes)
        return 1;
    if (bytes > job.out_cap || out_cursor > job.out_cap - bytes)
        return 0;
    mfc_put(out_window[out_active], job.out_ea + out_cursor, bytes,
        out_active ? TAG_OUT1 : TAG_OUT0, 0, 0);
    out_cursor += bytes;
    out_count = 0;
    out_active ^= 1u;
    wait_tag(out_active ? TAG_OUT1 : TAG_OUT0);
    return 1;
}

/* Vertices keep their arrival order in the output; only the indices follow the sorted order. */
static int convert_vertices(const spubatch_key_t *keys, uint32_t total)
{
    uint32_t chunk = total < SPUBATCH_VERTS_PER_CHUNK ? total : SPUBATCH_VERTS_PER_CHUNK;
    uint32_t buffer_id = 0, first = 0, left = 0, color = 0, poly = polys_done;
    int flip = 0;

    if (!total)
        return 1;
    if (!fetch_start(vert_window[0], job.verts_ea + (uint64_t)verts_done * 20u,
            chunk * 20u, TAG_VERT0))
        return 0;
    while (first < total) {
        uint64_t ea = job.verts_ea + (uint64_t)(verts_done + first) * 20u;
        const float *v = (const float *)(vert_window[buffer_id] + ((uint32_t)ea & 15u));
        uint32_t next_chunk = total - first - chunk;
        uint32_t i;
        if (next_chunk > SPUBATCH_VERTS_PER_CHUNK)
            next_chunk = SPUBATCH_VERTS_PER_CHUNK;
        if (next_chunk && !fetch_start(vert_window[buffer_id ^ 1u], ea + chunk * 20u,
                next_chunk * 20u, buffer_id ? TAG_VERT0 : TAG_VERT1))
            return 0;
        wait_tag(buffer_id ? TAG_VERT1 : TAG_VERT0);
        for (i = 0; i < chunk; i++, v += 5) {
            spubatch_vertex24_t *out;
            while (!left) {
                left = keys->num_verts;
                flip = (keys->bits & 1u) != 0;
                color = class_color[polys[poly].class_id];
                keys++;
                poly++;
            }
            left--;
            out = &out_window[out_active][out_count];
            out->x = v[0];
            out->y = v[1];
            out->z = v[2];
            out->u0 = v[3];
            out->v0 = flip ? 1.0f - v[4] : v[4];
            out->color = color;
            if (++out_count == SPUBATCH_OUT_VERTS && !flush_vertices(sizeof(out_window[0])))
                return 0;
        }
        first += chunk;
        chunk = next_chunk;
        buffer_id ^= 1u;
    }
    return 1;
}

static uint32_t load_polys(void)
{
    while (polys_done < progress.num_polys) {
        uint32_t count = progress.num_polys - polys_done;
        uint32_t total = 0, i;
        const spubatch_key_t *keys = (const spubatch_key_t *)key_window;
        if (count > SPUBATCH_DMA_BYTES / sizeof(spubatch_key_t))
            count = SPUBATCH_DMA_BYTES / sizeof(spubatch_key_t);
        if (!dma_get(key_window, job.keys_ea + (uint64_t)polys_done * sizeof(spubatch_key_t),
                count * sizeof(spubatch_key_t), TAG_KEY))
            return SPUBATCH_RESULT_BAD_JOB;
        for (i = 0; i < count; i++) {
            if ((keys[i].bits & ~1u) || keys[i].verts_index != verts_done + total
                || keys[i].num_verts > progress.num_verts - verts_done - total)
                return SPUBATCH_RESULT_INPUT;
            if (!insert_key(polys_done + i, &keys[i]))
                return SPUBATCH_RESULT_CAPACITY;
            total += keys[i].num_verts;
        }
        if (!convert_vertices(keys, total))
            return SPUBATCH_RESULT_CAPACITY;
        polys_done += count;
        verts_done += total;
    }
    return SPUBATCH_RESULT_OK;
}

static void counting_sort(void)
{
    uint32_t i, prefix = 0;
    for (i = 0; i < num_classes; i++) {
        uint16_t id = class_order[i];
        class_prefix[id] = prefix;
        class_cursor[id] = prefix;
        prefix += class_counts[id];
    }
    for (i = 0; i < polys_done; i++)
        sorted_order[class_cursor[polys[i].class_id]++] = i;
}

static uint32_t align_bytes(uint32_t value, uint32_t alignment)
{
    return (value + alignment - 1u) & ~(alignment - 1u);
}

static int flush_indices(void)
{
    uint32_t bytes = align_bytes(idx_count * 2u, 128u);
    if (!bytes)
        return 1;
    if (bytes > job.out_cap - idx_base || idx_cursor > job.out_cap - idx_base - bytes)
        return 0;
    mfc_put(idx_window[idx_active], job.out_ea + idx_base + idx_cursor, bytes,
        idx_active ? TAG_IDX1 : TAG_IDX0, 0, 0);
    idx_cursor += bytes;
    idx_count = 0;
    idx_active ^= 1u;
    wait_tag(idx_active ? TAG_IDX1 : TAG_IDX0);
    return 1;
}

static inline int put_index(uint32_t index)
{
    idx_window[idx_active][idx_count++] = (uint16_t)index;
    return idx_count < SPUBATCH_IDX_DMA_BYTES / 2u || flush_indices();
}

static int flush_records(void)
{
    uint32_t bytes;
    if (!record_window_count)
        return 1;
    if (records_written > job.rec_cap
        || record_window_count > job.rec_cap - records_written)
        return 0;
    bytes = record_window_count * sizeof(spubatch_record_t);
    if (!dma_put((uint8_t *)record_window,
            job.rec_ea + (uint64_t)records_written * sizeof(spubatch_record_t),
            bytes, TAG_META))
        return 0;
    records_written += record_window_count;
    record_window_count = 0;
    return 1;
}

static uint32_t emit_records(void)
{
    uint32_t rank;

    for (rank = 0; rank < num_classes; rank++) {
        uint32_t class_id = class_order[rank];
        uint32_t pos = class_prefix[class_id];
        uint32_t end = pos + class_counts[class_id];
        while (pos < end) {
            spubatch_record_t *record = &record_window[record_window_count];
            /* 24-byte vertices: an even first vertex keeps the attribute offset 16-byte aligned. */
            uint32_t base = polys[sorted_order[pos]].verts_index & ~1u;
            uint32_t start = pos, last = base, indices = 0;
            uint32_t ib_off = idx_base + idx_cursor;
            while (pos < end) {
                const spubatch_poly_t *poly = &polys[sorted_order[pos]];
                uint32_t first = poly->verts_index - base;
                uint32_t n = poly->num_verts, i;
                if (first + n > job.max_draw_verts)
                    break;
                for (i = 2; i < n; i++) {
                    if (!put_index(first) || !put_index(first + i - 1u) || !put_index(first + i))
                        return SPUBATCH_RESULT_CAPACITY;
                }
                if (n > 2u)
                    indices += 3u * (n - 2u);
                last = poly->verts_index + n;
                pos++;
            }
            if (pos == start)
                return SPUBATCH_RESULT_INPUT;
            while (idx_count & 63u)
                idx_window[idx_active][idx_count++] = 0;
            if (!flush_indices())
                return SPUBATCH_RESULT_CAPACITY;
            record->first = start;
            record->count = pos - start;
            record->vb_off = base * 24u;
            record->ib_off = ib_off;
            record->index_count = indices;
            record->vert_count = last - base;
            record->color = class_color[class_id];
            record->pad = 0;
            if (++record_window_count == SPUBATCH_RECORD_CHUNK && !flush_records())
                return SPUBATCH_RESULT_BAD_JOB;
        }
    }
    return flush_records() ? SPUBATCH_RESULT_OK : SPUBATCH_RESULT_BAD_JOB;
}

static int write_order(void)
{
    uint32_t bytes = polys_done * sizeof(uint32_t);
    return dma_put_order((const uint8_t *)sorted_order, job.order_ea, bytes);
}

static void put_status(uint32_t seq)
{
    mfc_write_tag_mask((1u << TAG_VERT0) | (1u << TAG_VERT1)
        | (1u << TAG_OUT0) | (1u << TAG_OUT1) | (1u << TAG_IDX0) | (1u << TAG_IDX1)
        | (1u << TAG_META));
    mfc_read_tag_status_all();
    status.done_seq = seq;
    mfc_put(&status, job.status_ea, sizeof(status), TAG_STATUS, 0, 0);
    wait_tag(TAG_STATUS);
}

static uint32_t run_job(uint32_t seq)
{
    uint32_t result, vert_bytes;

    memset(&status, 0, sizeof(status));
    if (job.seq != seq || !job.keys_ea || !job.verts_ea || !job.out_ea
        || !job.rec_ea || !job.order_ea || !job.progress_ea
        || (job.keys_ea & 127u) || (job.out_ea & 127u)
        || (job.rec_ea & 127u) || (job.order_ea & 127u)
        || (job.progress_ea & 15u) || !job.out_cap || !job.rec_cap
        || !job.max_draw_verts || job.max_draw_verts > 65535u)
        return SPUBATCH_RESULT_BAD_JOB;
    num_classes = polys_done = verts_done = 0;
    out_active = out_count = out_cursor = 0;
    idx_active = idx_count = idx_cursor = 0;
    record_window_count = records_written = 0;
    memset(hash_table, 0, sizeof(hash_table));

    for (;;) {
        uint32_t before = polys_done, start;
        if (!dma_get((uint8_t *)&progress, job.progress_ea, sizeof(progress), TAG_JOB)
            || progress.seq != seq)
            return SPUBATCH_RESULT_BAD_JOB;
        if (progress.state == SPUBATCH_STATE_CANCEL)
            return SPUBATCH_RESULT_CANCELLED;
        if (progress.num_polys > SPUBATCH_MAX_POLYS || progress.num_polys > job.rec_cap)
            return SPUBATCH_RESULT_CAPACITY;
        result = load_polys();
        if (result != SPUBATCH_RESULT_OK)
            return result;
        if (progress.state == SPUBATCH_STATE_FINAL)
            break;
        start = spu_read_decrementer();
        while (polys_done == before && start - spu_read_decrementer() < SPUBATCH_POLL_TICKS)
            ;
    }
    if (!flush_vertices(align_bytes(out_count * 24u, 16u)))
        return SPUBATCH_RESULT_CAPACITY;
    vert_bytes = align_bytes(verts_done * 24u, 16u);
    idx_base = align_bytes(vert_bytes, 128u);
    if (idx_base > job.out_cap)
        return SPUBATCH_RESULT_CAPACITY;
    counting_sort();
    if (!write_order())
        return SPUBATCH_RESULT_BAD_JOB;
    result = emit_records();
    status.num_records = records_written;
    status.vert_bytes_used = vert_bytes;
    status.index_bytes_used = idx_cursor;
    return result;
}

int main(uint64_t job_ea_arg, uint64_t arg1, uint64_t arg2, uint64_t arg3)
{
    uint64_t job_ea = job_ea_arg;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    spu_write_decrementer(0xffffffffu);

    for (;;) {
        uint32_t seq = spu_read_in_mbox();
        uint32_t result;
        if (!dma_get((uint8_t *)&job, job_ea, sizeof(job), TAG_JOB))
            continue;
        if (!job.status_ea || (job.status_ea & 127u))
            continue;
        if (!seq) {
            memset(&status, 0, sizeof(status));
            status.result = SPUBATCH_RESULT_QUIT_ACK;
            status.out_io_off = job.out_io_off;
            put_status(0);
            spu_thread_exit(0);
        }
        result = run_job(seq);
        status.result = result;
        status.out_io_off = job.out_io_off;
        put_status(seq);
    }
    return 0;
}
