#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/systime.h>
#include <sys/spu.h>
#include <sys/thread.h>
#include <lv2/spu.h>

#include "ps3_mem.h"
#include "ps3_platform.h"
#include "ps3_spubatch.h"

extern const uint8_t spu_batch_elf[];

#define PS3_SPUBATCH_SPU_COUNT 6
#define PS3_SPUBATCH_PRIORITY 100
#define PS3_SPUBATCH_TIMEOUT_DIV 20u
#define PS3_SPUBATCH_SPIN_DIV 500u
#define PS3_SPUBATCH_LWSYNC() __asm__ volatile("lwsync" ::: "memory")
#define PS3_SPUBATCH_SYNC() __asm__ volatile("sync" ::: "memory")

typedef struct {
    spubatch_job_t *job;
    spubatch_status_t *status;
    volatile spubatch_progress_t *progress;
    spubatch_key_t *keys;
    spubatch_record_t *records;
    uint32_t *order;
    uint32_t key_capacity;
    size_t charged;
    sys_spu_group_t group;
    sys_spu_thread_t thread;
    uint8_t group_created;
    uint8_t started;
    uint8_t enabled;
    uint8_t warned;
    uint8_t streaming;
    uint32_t sequence;
} ps3_spubatch_state_t;

static ps3_spubatch_state_t batch;

consvar_t cv_ps3spubatch = {"ps3_spubatch", "On", 0, CV_OnOff, NULL, 0, NULL, NULL, 0, 0, NULL};

static void PS3_SPUBatchWarn(void)
{
    if (!batch.warned) {
        ps3_log("PS3 SPU batch path disabled; using the PPU batch path");
        batch.warned = 1;
    }
}

static void PS3_SPUBatchJoin(void)
{
    uint32_t cause, status;
    if (!batch.group_created || !batch.started)
        return;
    sysSpuThreadGroupJoin(batch.group, &cause, &status);
    batch.started = 0;
}

static void PS3_SPUBatchDisable(void)
{
    batch.enabled = 0;
    batch.streaming = 0;
    if (batch.group_created && batch.started) {
        sysSpuThreadGroupTerminate(batch.group, 0);
        PS3_SPUBatchJoin();
    }
    PS3_SPUBatchWarn();
}

void PS3_SPUBatch_Shutdown(void)
{
    uint8_t warned;

    PS3_SPUBatch_Cancel();
    warned = batch.warned;
    if (batch.group_created && batch.started) {
        uint64_t start, limit;
        uint64_t frequency = sysGetTimebaseFrequency();
        uint32_t polls = 0;
        memset(batch.status, 0, sizeof(*batch.status));
        PS3_SPUBATCH_LWSYNC();
        if (sysSpuThreadWriteMb(batch.thread, 0) == 0) {
            start = __builtin_ppc_get_timebase();
            limit = frequency ? frequency / PS3_SPUBATCH_TIMEOUT_DIV : 4000000ULL;
            while (((volatile spubatch_status_t *)batch.status)->result != SPUBATCH_RESULT_QUIT_ACK
                && __builtin_ppc_get_timebase() - start < limit && polls++ < 200000u)
                usleep(10);
        }
        if (((volatile spubatch_status_t *)batch.status)->result != SPUBATCH_RESULT_QUIT_ACK)
            sysSpuThreadGroupTerminate(batch.group, 0);
        PS3_SPUBatchJoin();
    }
    if (batch.group_created)
        sysSpuThreadGroupDestroy(batch.group);
    free(batch.keys);
    free(batch.records);
    free(batch.order);
    free(batch.job);
    free(batch.status);
    free((void *)batch.progress);
    if (batch.charged)
        ps3_mem_charge_external(-(int64_t)batch.charged);
    memset(&batch, 0, sizeof(batch));
    batch.warned = warned;
}

int PS3_SPUBatch_Init(void)
{
    sysSpuImage image;
    sysSpuThreadGroupAttribute group_attributes;
    sysSpuThreadAttribute thread_attributes;
    sysSpuThreadArgument arguments;
    s32 result;
    int imported = 0;

    PS3_SPUBatch_Shutdown();
    batch.job = memalign(128, sizeof(*batch.job));
    batch.status = memalign(128, sizeof(*batch.status));
    batch.progress = memalign(128, 128);
    if (!batch.job || !batch.status || !batch.progress)
        goto failed;
    memset(batch.job, 0, sizeof(*batch.job));
    memset(batch.status, 0, sizeof(*batch.status));
    batch.job->status_ea = (uint64_t)(uintptr_t)batch.status;
    batch.charged = sizeof(*batch.job) + sizeof(*batch.status) + 128;
    ps3_mem_charge_external((int64_t)batch.charged);

    sysSpuInitialize(PS3_SPUBATCH_SPU_COUNT, 0);
    result = sysSpuImageImport(&image, spu_batch_elf, 0);
    if (result != 0)
        goto failed;
    imported = 1;

    sysSpuThreadGroupAttributeInitialize(group_attributes);
    sysSpuThreadGroupAttributeName(group_attributes, "kartbatch");
    result = sysSpuThreadGroupCreate(&batch.group, 1, PS3_SPUBATCH_PRIORITY, &group_attributes);
    if (result != 0)
        goto failed;
    batch.group_created = 1;

    sysSpuThreadAttributeInitialize(thread_attributes);
    sysSpuThreadAttributeName(thread_attributes, "kartbatch");
    sysSpuThreadArgumentInitialize(arguments);
    arguments.arg0 = (uint64_t)(uintptr_t)batch.job;
    result = sysSpuThreadInitialize(&batch.thread, batch.group, 0, &image,
        &thread_attributes, &arguments);
    if (result != 0)
        goto failed;
    result = sysSpuThreadGroupStart(batch.group);
    if (result != 0)
        goto failed;
    batch.started = 1;
    batch.enabled = 1;
    sysSpuImageClose(&image);
    return 1;

failed:
    if (imported)
        sysSpuImageClose(&image);
    PS3_SPUBatch_Shutdown();
    PS3_SPUBatchWarn();
    return 0;
}

int PS3_SPUBatch_Reserve(uint32_t capacity)
{
    spubatch_key_t *keys;
    spubatch_record_t *records;
    uint32_t *order;
    size_t key_bytes, record_bytes, order_bytes, total;
    size_t old_total;

    if (capacity > SPUBATCH_MAX_POLYS)
        capacity = SPUBATCH_MAX_POLYS;
    if (!batch.enabled || capacity <= batch.key_capacity)
        return batch.enabled && batch.key_capacity >= capacity;
    key_bytes = (size_t)capacity * sizeof(*keys);
    record_bytes = (size_t)capacity * sizeof(*records);
    order_bytes = (size_t)capacity * sizeof(*order);
    if (key_bytes / sizeof(*keys) != capacity
        || record_bytes / sizeof(*records) != capacity
        || order_bytes / sizeof(*order) != capacity)
        return 0;
    total = key_bytes + record_bytes + order_bytes;
    if (total < key_bytes || total < record_bytes)
        return 0;
    old_total = (size_t)batch.key_capacity
        * (sizeof(*keys) + sizeof(*records) + sizeof(*order));

    PS3_SPUBatch_Cancel();
    keys = memalign(128, key_bytes);
    records = memalign(128, record_bytes);
    order = memalign(128, order_bytes);
    if (!keys || !records || !order) {
        free(keys);
        free(records);
        free(order);
        return 0;
    }
    if (batch.keys)
        memcpy(keys, batch.keys, (size_t)batch.key_capacity * sizeof(*keys));
    free(batch.keys);
    free(batch.records);
    free(batch.order);
    batch.keys = keys;
    batch.records = records;
    batch.order = order;
    batch.key_capacity = capacity;
    batch.charged += total - old_total;
    ps3_mem_charge_external((int64_t)(total - old_total));
    return 1;
}

int PS3_SPUBatch_Available(uint32_t num_polys)
{
    return batch.enabled && batch.started && batch.job && batch.status
        && batch.keys && batch.records && batch.order && batch.key_capacity >= num_polys;
}

spubatch_key_t *PS3_SPUBatch_Key(uint32_t index)
{
    return batch.keys && index < batch.key_capacity ? &batch.keys[index] : NULL;
}

static void PS3_SPUBatchPublish(uint32_t num_polys, uint32_t num_verts, uint32_t state)
{
    /* The SPU may read the keys and vertices as soon as it sees the counts. */
    PS3_SPUBATCH_LWSYNC();
    batch.progress->num_verts = num_verts;
    PS3_SPUBATCH_LWSYNC();
    batch.progress->num_polys = num_polys;
    PS3_SPUBATCH_LWSYNC();
    batch.progress->state = state;
}

static int PS3_SPUBatchWait(void)
{
    uint64_t frequency = sysGetTimebaseFrequency();
    uint64_t limit = frequency ? frequency / PS3_SPUBATCH_TIMEOUT_DIV : 4000000ULL;
    uint64_t spin = frequency ? frequency / PS3_SPUBATCH_SPIN_DIV : 160000ULL;
    uint64_t start = __builtin_ppc_get_timebase();
    uint32_t polls = 0;

    batch.streaming = 0;
    /* Little is left to do by now; a usleep would cost more than the rest of the job. */
    while (((volatile spubatch_status_t *)batch.status)->done_seq != batch.sequence) {
        uint64_t elapsed = __builtin_ppc_get_timebase() - start;
        if (elapsed >= limit || polls >= 200000u)
            break;
        if (elapsed >= spin) {
            usleep(10);
            polls++;
        }
    }
    if (((volatile spubatch_status_t *)batch.status)->done_seq != batch.sequence) {
        PS3_SPUBatchDisable();
        return 0;
    }
    PS3_SPUBATCH_LWSYNC();
    return 1;
}

/* Starts a job with no polygons. Feed adds them while the PPE still collects, Finish ends the job. */
int PS3_SPUBatch_Begin(uint64_t verts_ea, uint64_t out_ea, uint32_t out_cap,
    uint32_t out_io_off, uint32_t initial_color, uint32_t flag_modulated)
{
    PS3_SPUBatch_Cancel();
    if (!PS3_SPUBatch_Available(1) || !verts_ea || !out_ea || !out_cap)
        return 0;
    if (!++batch.sequence)
        ++batch.sequence;
    memset(batch.job, 0, sizeof(*batch.job));
    batch.job->keys_ea = (uint64_t)(uintptr_t)batch.keys;
    batch.job->verts_ea = verts_ea;
    batch.job->out_ea = out_ea;
    batch.job->rec_ea = (uint64_t)(uintptr_t)batch.records;
    batch.job->order_ea = (uint64_t)(uintptr_t)batch.order;
    batch.job->status_ea = (uint64_t)(uintptr_t)batch.status;
    batch.job->progress_ea = (uint64_t)(uintptr_t)batch.progress;
    batch.job->out_cap = out_cap;
    batch.job->out_io_off = out_io_off;
    batch.job->rec_cap = batch.key_capacity;
    batch.job->initial_color = initial_color;
    batch.job->flag_modulated = flag_modulated;
    batch.job->max_draw_verts = 65535u;
    batch.job->seq = batch.sequence;
    memset(batch.status, 0, sizeof(*batch.status));
    batch.progress->seq = batch.sequence;
    batch.progress->num_verts = 0;
    batch.progress->num_polys = 0;
    batch.progress->state = SPUBATCH_STATE_OPEN;
    /* The SPU reads the job by DMA: every store must be performed before the kick. */
    PS3_SPUBATCH_SYNC();
    if (sysSpuThreadWriteMb(batch.thread, batch.sequence) != 0) {
        PS3_SPUBatchDisable();
        return 0;
    }
    batch.streaming = 1;
    return 1;
}

void PS3_SPUBatch_Feed(uint32_t num_polys, uint32_t num_verts)
{
    if (batch.streaming)
        PS3_SPUBatchPublish(num_polys, num_verts, SPUBATCH_STATE_OPEN);
}

int PS3_SPUBatch_Finish(uint32_t num_polys, uint32_t num_verts)
{
    if (!batch.streaming)
        return 0;
    PS3_SPUBatchPublish(num_polys, num_verts, SPUBATCH_STATE_FINAL);
    return PS3_SPUBatchWait() && batch.status->result == SPUBATCH_RESULT_OK;
}

/* After this the SPU no longer reads the keys or vertices, nor writes the output. */
void PS3_SPUBatch_Cancel(void)
{
    if (!batch.streaming)
        return;
    batch.progress->state = SPUBATCH_STATE_CANCEL;
    PS3_SPUBatchWait();
}

int PS3_SPUBatch_Streaming(void)
{
    return batch.streaming;
}

const spubatch_status_t *PS3_SPUBatch_Status(void)
{
    return batch.status;
}

const spubatch_record_t *PS3_SPUBatch_Records(void)
{
    return batch.records;
}

const uint32_t *PS3_SPUBatch_Order(void)
{
    return batch.order;
}
