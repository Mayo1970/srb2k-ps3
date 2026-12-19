#ifndef SPU_BATCH_SHARED_H
#define SPU_BATCH_SHARED_H

#include <stdint.h>

#define SPUBATCH_MAX_POLYS 6144u
#define SPUBATCH_MAX_CLASSES 1024u
#define SPUBATCH_RESULT_OK 0u
#define SPUBATCH_RESULT_BAD_JOB 1u
#define SPUBATCH_RESULT_CAPACITY 2u
#define SPUBATCH_RESULT_INPUT 3u
#define SPUBATCH_RESULT_CANCELLED 4u
#define SPUBATCH_RESULT_QUIT_ACK 0xffffffffu
#define SPUBATCH_KEY_INVALID_VERTS 0x8000u

typedef struct {
    int32_t shader_key;
    uint32_t shader;
    uint32_t tex;
    uint32_t flags;
    uint32_t poly;
    uint32_t tint;
    uint32_t fade;
    uint32_t light;
    uint32_t fade_start;
    uint32_t fade_end;
    uint32_t verts_index;
    uint16_t num_verts;
    uint16_t bits;
} spubatch_key_t;

#define SPUBATCH_STATE_OPEN 0u
#define SPUBATCH_STATE_FINAL 1u
#define SPUBATCH_STATE_CANCEL 2u

/* The PPE raises these counts while it collects polygons. The SPU reads all four words in one
 * 16-byte DMA, so it sees them together. */
typedef struct __attribute__((aligned(16))) {
    uint32_t seq;
    uint32_t num_verts;
    uint32_t num_polys;
    uint32_t state;
} spubatch_progress_t;

typedef struct __attribute__((aligned(128))) {
    uint64_t keys_ea;
    uint64_t verts_ea;
    uint64_t out_ea;
    uint64_t rec_ea;
    uint64_t order_ea;
    uint64_t status_ea;
    uint64_t progress_ea;
    uint32_t out_cap;
    uint32_t out_io_off;
    uint32_t rec_cap;
    uint32_t initial_color;
    uint32_t flag_modulated;
    uint32_t max_draw_verts;
    uint32_t seq;
    uint8_t reserved[44];
} spubatch_job_t;

typedef struct {
    uint32_t first;
    uint32_t count;
    uint32_t vb_off;
    uint32_t ib_off;
    uint32_t index_count;
    uint32_t vert_count;
    uint32_t color;
    uint32_t pad;
} spubatch_record_t;

typedef struct __attribute__((aligned(128))) {
    uint32_t result;
    uint32_t num_records;
    uint32_t vert_bytes_used;
    uint32_t index_bytes_used;
    uint32_t out_io_off;
    uint8_t reserved[104];
    uint32_t done_seq;
} spubatch_status_t;

typedef char spubatch_key_size_check[(sizeof(spubatch_key_t) == 48) ? 1 : -1];
typedef char spubatch_progress_size_check[(sizeof(spubatch_progress_t) == 16) ? 1 : -1];
typedef char spubatch_job_size_check[(sizeof(spubatch_job_t) == 128) ? 1 : -1];
typedef char spubatch_record_size_check[(sizeof(spubatch_record_t) == 32) ? 1 : -1];
typedef char spubatch_status_size_check[(sizeof(spubatch_status_t) == 128) ? 1 : -1];

#endif
