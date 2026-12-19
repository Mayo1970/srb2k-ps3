#include <stdint.h>
#include <string.h>

#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <sys/spu_thread.h>

#include "spu_batch_shared.h"

#define SPUBATCH_HASH_SIZE 2048u
#define SPUBATCH_DMA_BYTES 8192u
#define SPUBATCH_VERTS_PER_CHUNK 400u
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

/* Each stream owns its two staging buffers and tags, so the vertex and index streams never share LS. */
typedef struct {
    uint64_t ea;
    uint8_t *buf[2];
    uint32_t tag[2];
    uint32_t buf_size;
    uint32_t capacity;
    uint32_t cursor;
    uint32_t used;
    uint32_t base_off;
    uint32_t active;
    uint32_t busy[2];
} spubatch_writer_t;

static spubatch_job_t job __attribute__((aligned(128)));
static spubatch_status_t status __attribute__((aligned(128)));
static spubatch_key_t classes[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static spubatch_poly_t polys[SPUBATCH_MAX_POLYS] __attribute__((aligned(128)));
static uint16_t hash_table[SPUBATCH_HASH_SIZE] __attribute__((aligned(128)));
static uint32_t class_counts[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static uint32_t class_prefix[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static uint32_t class_cursor[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static uint16_t class_order[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static uint16_t class_rank[SPUBATCH_MAX_CLASSES] __attribute__((aligned(128)));
static uint32_t sorted_order[SPUBATCH_MAX_POLYS] __attribute__((aligned(128)));
static uint8_t key_window[SPUBATCH_DMA_BYTES] __attribute__((aligned(128)));
static uint8_t vert_window[2][SPUBATCH_DMA_BYTES] __attribute__((aligned(128)));
static uint8_t out_window[2][SPUBATCH_DMA_BYTES] __attribute__((aligned(128)));
static uint8_t idx_window[2][SPUBATCH_IDX_DMA_BYTES] __attribute__((aligned(128)));
static spubatch_record_t record_window[SPUBATCH_RECORD_CHUNK] __attribute__((aligned(128)));
static uint8_t zero_pad[128] __attribute__((aligned(128)));

static uint32_t num_classes;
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

static int load_keys(void)
{
    uint32_t first = 0;
    num_classes = 0;
    memset(hash_table, 0, sizeof(hash_table));
    memset(class_counts, 0, sizeof(class_counts));
    while (first < job.num_polys) {
        uint32_t count = job.num_polys - first;
        uint32_t max_count = SPUBATCH_DMA_BYTES / sizeof(spubatch_key_t);
        uint32_t bytes, i;
        const spubatch_key_t *keys;
        if (count > max_count)
            count = max_count;
        bytes = count * sizeof(spubatch_key_t);
        if (!dma_get(key_window, job.keys_ea + (uint64_t)first * sizeof(spubatch_key_t),
                bytes, TAG_KEY))
            return SPUBATCH_RESULT_BAD_JOB;
        keys = (const spubatch_key_t *)key_window;
        for (i = 0; i < count; i++) {
            const spubatch_key_t *key = &keys[i];
            if ((key->bits & SPUBATCH_KEY_INVALID_VERTS) || (key->bits & ~1u)
                || key->verts_index > job.num_verts
                || (uint32_t)key->num_verts > job.num_verts - key->verts_index)
                return SPUBATCH_RESULT_INPUT;
            if (!insert_key(first + i, key))
                return SPUBATCH_RESULT_CAPACITY;
        }
        first += count;
    }
    return SPUBATCH_RESULT_OK;
}

static void sort_classes(void)
{
    uint32_t i;
    for (i = 0; i < num_classes; i++)
        class_order[i] = (uint16_t)i;
    for (i = 1; i < num_classes; i++) {
        uint16_t value = class_order[i];
        uint32_t pos = i;
        while (pos && class_less(value, class_order[pos - 1u])) {
            class_order[pos] = class_order[pos - 1u];
            pos--;
        }
        class_order[pos] = value;
    }
    {
        uint32_t prefix = 0;
        for (i = 0; i < num_classes; i++) {
            uint16_t id = class_order[i];
            class_rank[id] = (uint16_t)i;
            class_prefix[i] = prefix;
            class_cursor[i] = prefix;
            prefix += class_counts[id];
        }
    }
}

static int counting_sort(void)
{
    uint32_t i;
    for (i = 0; i < job.num_polys; i++) {
        uint16_t class_id = polys[i].class_id;
        uint16_t rank;
        if (class_id >= num_classes)
            return 0;
        rank = class_rank[class_id];
        if (rank >= num_classes || class_cursor[rank] >= job.num_polys)
            return 0;
        sorted_order[class_cursor[rank]++] = i;
    }
    return 1;
}

static uint32_t align_bytes(uint32_t value, uint32_t alignment)
{
    return (value + alignment - 1u) & ~(alignment - 1u);
}

static int preflight(uint32_t *num_records, uint32_t *vert_bytes,
    uint32_t *index_base, uint32_t *index_bytes)
{
    uint64_t verts_total = 0;
    uint64_t indices_total = 0;
    uint32_t rank, records = 0;

    for (rank = 0; rank < num_classes; rank++) {
        uint16_t class_id = class_order[rank];
        uint32_t pos = class_prefix[rank];
        uint32_t end = pos + class_counts[class_id];
        while (pos < end) {
            uint32_t record_verts = 0, record_indices = 0, record_polys = 0;
            while (pos < end) {
                uint32_t poly_index = sorted_order[pos];
                if (poly_index >= job.num_polys
                    || polys[poly_index].class_id != class_id)
                    return 0;
                uint32_t n = polys[poly_index].num_verts;
                if (n > job.max_draw_verts)
                    return 0;
                if (record_polys && record_verts + n > job.max_draw_verts)
                    break;
                record_verts += n;
                if (n >= 3u)
                    record_indices += 3u * (n - 2u);
                record_polys++;
                pos++;
            }
            if (!record_polys)
                return 0;
            verts_total += align_bytes(record_verts * 24u, 16u);
            indices_total += align_bytes(record_indices * 2u, 128u);
            records++;
        }
    }
    if (verts_total > UINT32_MAX || indices_total > UINT32_MAX
        || records > job.rec_cap)
        return 0;
    *vert_bytes = (uint32_t)verts_total;
    *index_base = align_bytes(*vert_bytes, 128u);
    if ((uint64_t)*index_base + indices_total > job.out_cap)
        return 0;
    *num_records = records;
    *index_bytes = (uint32_t)indices_total;
    return 1;
}

static int writer_flush(spubatch_writer_t *writer)
{
    uint32_t slot = writer->active;
    uint32_t tag = writer->tag[slot];
    uint8_t *buffer = writer->buf[slot];
    uint64_t destination;
    if (!writer->used)
        return 1;
    if ((writer->used & 15u) || writer->used > writer->buf_size
        || writer->cursor > writer->capacity
        || writer->used > writer->capacity - writer->cursor
        || writer->base_off > job.out_cap
        || writer->cursor > job.out_cap - writer->base_off
        || writer->used > job.out_cap - writer->base_off - writer->cursor)
        return 0;
    destination = writer->ea + writer->cursor;
    if ((destination & 15u) || ((uintptr_t)buffer & 15u))
        return 0;
    mfc_put(buffer, destination, writer->used, tag, 0, 0);
    writer->busy[slot] = 1;
    writer->cursor += writer->used;
    writer->used = 0;
    writer->active ^= 1u;
    /* The next buffer may still be the source of the put issued two flushes ago. */
    if (writer->busy[writer->active]) {
        wait_tag(writer->tag[writer->active]);
        writer->busy[writer->active] = 0;
    }
    return 1;
}

static int writer_append(spubatch_writer_t *writer, const void *data, uint32_t bytes)
{
    const uint8_t *source = (const uint8_t *)data;
    while (bytes) {
        uint32_t room = writer->buf_size - writer->used;
        uint32_t copy = bytes < room ? bytes : room;
        if (!room) {
            if (!writer_flush(writer))
                return 0;
            continue;
        }
        memcpy(writer->buf[writer->active] + writer->used, source, copy);
        writer->used += copy;
        source += copy;
        bytes -= copy;
    }
    return 1;
}

static int writer_finish(spubatch_writer_t *writer, uint32_t alignment)
{
    uint32_t pad = (alignment - ((writer->cursor + writer->used) & (alignment - 1u)))
        & (alignment - 1u);
    if (pad && !writer_append(writer, zero_pad, pad))
        return 0;
    if (writer->used && !writer_flush(writer))
        return 0;
    return 1;
}

static int writer_drain(spubatch_writer_t *writer)
{
    if (writer->busy[0]) {
        wait_tag(writer->tag[0]);
        writer->busy[0] = 0;
    }
    if (writer->busy[1]) {
        wait_tag(writer->tag[1]);
        writer->busy[1] = 0;
    }
    return 1;
}

static void writer_init(spubatch_writer_t *writer, uint64_t ea, uint32_t capacity,
    uint32_t base_off, int index_stream)
{
    memset(writer, 0, sizeof(*writer));
    writer->ea = ea;
    writer->capacity = capacity;
    writer->base_off = base_off;
    if (index_stream) {
        writer->buf[0] = idx_window[0];
        writer->buf[1] = idx_window[1];
        writer->tag[0] = TAG_IDX0;
        writer->tag[1] = TAG_IDX1;
        writer->buf_size = SPUBATCH_IDX_DMA_BYTES;
    } else {
        writer->buf[0] = out_window[0];
        writer->buf[1] = out_window[1];
        writer->tag[0] = TAG_OUT0;
        writer->tag[1] = TAG_OUT1;
        writer->buf_size = SPUBATCH_DMA_BYTES;
    }
}

static int stream_polygon(uint32_t poly_index, uint32_t class_id, uint32_t record_base,
    uint32_t color, spubatch_writer_t *vertex_writer, spubatch_writer_t *index_writer)
{
    const spubatch_poly_t *poly;
    const spubatch_key_t *key;
    uint32_t total;
    uint32_t first = 0, buffer_id = 0;
    uint32_t local_base = record_base;
    uint32_t index_count = 0;
    uint32_t verts_ea_off, chunk;
    int flip;

    if (poly_index >= job.num_polys || class_id >= num_classes)
        return 0;
    poly = &polys[poly_index];
    key = &classes[class_id];
    total = poly->num_verts;
    verts_ea_off = poly->verts_index;
    chunk = total < SPUBATCH_VERTS_PER_CHUNK ? total : SPUBATCH_VERTS_PER_CHUNK;
    flip = (key->bits & 1u) != 0;
    if (poly->class_id != class_id
        || verts_ea_off > job.num_verts || total > job.num_verts - verts_ea_off)
        return 0;
    if (chunk && !fetch_start(vert_window[buffer_id],
            job.verts_ea + (uint64_t)verts_ea_off * 20u, chunk * 20u,
            buffer_id ? TAG_VERT1 : TAG_VERT0))
        return 0;
    while (first < total) {
        uint32_t tag = buffer_id ? TAG_VERT1 : TAG_VERT0;
        uint32_t next = first + chunk;
        if (next < total) {
            uint32_t next_chunk = total - next;
            uint32_t next_id = buffer_id ^ 1u;
            uint32_t next_tag = next_id ? TAG_VERT1 : TAG_VERT0;
            if (next_chunk > SPUBATCH_VERTS_PER_CHUNK)
                next_chunk = SPUBATCH_VERTS_PER_CHUNK;
            if (!fetch_start(vert_window[next_id],
                    job.verts_ea + (uint64_t)(verts_ea_off + next) * 20u,
                    next_chunk * 20u, next_tag))
                return 0;
        }
        wait_tag(tag);
        {
            uint32_t i;
            const uint8_t *source = vert_window[buffer_id]
                + (((uint32_t)(job.verts_ea + (uint64_t)(verts_ea_off + first) * 20u)) & 15u);
            for (i = 0; i < chunk; i++) {
                const float *v = (const float *)(source + i * 20u);
                spubatch_vertex24_t out;
                out.x = v[0];
                out.y = v[1];
                out.z = v[2];
                out.u0 = v[3];
                out.v0 = flip ? 1.0f - v[4] : v[4];
                out.color = color;
                if (!writer_append(vertex_writer, &out, sizeof(out)))
                    return 0;
                if (first + i >= 2u) {
                    uint16_t indices[3];
                    indices[0] = (uint16_t)local_base;
                    indices[1] = (uint16_t)(local_base + first + i - 1u);
                    indices[2] = (uint16_t)(local_base + first + i);
                    if (!writer_append(index_writer, indices, sizeof(indices)))
                        return 0;
                    index_count += 3u;
                }
            }
        }
        first += chunk;
        if (first < total) {
            buffer_id ^= 1u;
            chunk = total - first;
            if (chunk > SPUBATCH_VERTS_PER_CHUNK)
                chunk = SPUBATCH_VERTS_PER_CHUNK;
        }
    }
    return index_count == (total >= 3u ? 3u * (total - 2u) : 0u);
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

static int emit_records(uint32_t expected_records, uint32_t vert_bytes,
    uint32_t index_base, uint32_t index_bytes)
{
    uint32_t rank, order_pos = 0, record_number = 0;
    uint32_t vert_off = 0, index_off = 0;
    uint32_t previous_class = UINT32_MAX, previous_color = job.initial_color;
    const spubatch_key_t *previous_key = NULL;

    record_window_count = 0;
    records_written = 0;
    for (rank = 0; rank < num_classes; rank++) {
        uint16_t class_id = class_order[rank];
        const spubatch_key_t *key = &classes[class_id];
        uint32_t pos = class_prefix[rank];
        uint32_t end = pos + class_counts[class_id];
        while (pos < end) {
            spubatch_record_t record;
            uint32_t start = pos, vertices = 0, indices = 0, count = 0;
            uint32_t vb_size, ib_size, i, base_vertex = 0;
            uint32_t color = previous_color;
            while (pos < end) {
                uint32_t poly_index = sorted_order[pos];
                uint32_t n = polys[poly_index].num_verts;
                if (count && vertices + n > job.max_draw_verts)
                    break;
                vertices += n;
                if (n >= 3u)
                    indices += 3u * (n - 2u);
                count++;
                pos++;
            }
            if (record_number == 0) {
                color = (key->flags & job.flag_modulated) ? key->poly : job.initial_color;
            } else if (previous_class != class_id
                && (key->flags & job.flag_modulated) && previous_key
                && (key->poly != previous_key->poly || key->tint != previous_key->tint
                    || key->fade != previous_key->fade || key->light != previous_key->light
                    || key->fade_start != previous_key->fade_start
                    || key->fade_end != previous_key->fade_end)) {
                color = key->poly;
            }
            vb_size = align_bytes(vertices * 24u, 16u);
            ib_size = align_bytes(indices * 2u, 128u);
            vert_off = align_bytes(vert_off, 16u);
            index_off = align_bytes(index_off, 128u);
            record.first = order_pos;
            record.count = count;
            record.vb_off = vert_off;
            record.ib_off = index_base + index_off;
            record.index_count = indices;
            record.vert_count = vertices;
            record.color = color;
            record.pad = 0;

            {
                spubatch_writer_t vertex_writer, index_writer;
                writer_init(&vertex_writer, job.out_ea + record.vb_off, vb_size, record.vb_off, 0);
                writer_init(&index_writer, job.out_ea + record.ib_off, ib_size, record.ib_off, 1);
                for (i = start; i < pos; i++) {
                    uint32_t poly_index = sorted_order[i];
                    if (!stream_polygon(poly_index, class_id, base_vertex,
                            color, &vertex_writer, &index_writer))
                        return 0;
                    base_vertex += polys[poly_index].num_verts;
                }
                if (!writer_finish(&vertex_writer, 16u)
                    || !writer_finish(&index_writer, 128u)
                    || !writer_drain(&vertex_writer)
                    || !writer_drain(&index_writer))
                    return 0;
            }

            record_window[record_window_count++] = record;
            if (record_window_count == SPUBATCH_RECORD_CHUNK && !flush_records())
                return 0;

            order_pos += count;
            vert_off += vb_size;
            index_off += ib_size;
            previous_color = color;
            previous_class = class_id;
            previous_key = key;
            record_number++;
        }
    }
    if (!flush_records() || record_number != expected_records
        || vert_off != vert_bytes || index_off != index_bytes)
        return 0;
    return 1;
}

static int write_order(void)
{
    uint32_t bytes = job.num_polys * sizeof(uint32_t);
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
    uint32_t records = 0, vert_bytes = 0, index_base = 0, index_bytes = 0;
    uint32_t result;

    memset(&status, 0, sizeof(status));
    status.out_io_off = job.out_io_off;
    if (job.seq != seq || !job.keys_ea || !job.verts_ea || !job.out_ea
        || !job.rec_ea || !job.order_ea || !job.status_ea
        || (job.keys_ea & 127u) || (job.out_ea & 127u)
        || (job.rec_ea & 127u) || (job.order_ea & 127u)
        || (job.status_ea & 127u) || !job.out_cap || !job.max_draw_verts
        || job.max_draw_verts > 65535u || job.num_polys > SPUBATCH_MAX_POLYS
        || !job.rec_cap || job.num_polys > job.rec_cap)
        return SPUBATCH_RESULT_BAD_JOB;
    result = load_keys();
    if (result != SPUBATCH_RESULT_OK)
        return result;
    sort_classes();
    if (!counting_sort())
        return SPUBATCH_RESULT_INPUT;
    if (!preflight(&records, &vert_bytes, &index_base, &index_bytes))
        return SPUBATCH_RESULT_CAPACITY;
    if (!write_order())
        return SPUBATCH_RESULT_BAD_JOB;
    status.num_records = records;
    status.vert_bytes_used = vert_bytes;
    status.index_bytes_used = index_bytes;
    if (!emit_records(records, vert_bytes, index_base, index_bytes))
        return SPUBATCH_RESULT_BAD_JOB;
    return SPUBATCH_RESULT_OK;
}

int main(uint64_t job_ea_arg, uint64_t arg1, uint64_t arg2, uint64_t arg3)
{
    uint64_t job_ea = job_ea_arg;
    (void)arg1;
    (void)arg2;
    (void)arg3;
    memset(zero_pad, 0, sizeof(zero_pad));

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
