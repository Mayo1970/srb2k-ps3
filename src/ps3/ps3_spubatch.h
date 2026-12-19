#ifndef PS3_SPUBATCH_H
#define PS3_SPUBATCH_H

#include <stdint.h>

#include "spu/spu_batch_shared.h"
#include "../command.h"

extern consvar_t cv_ps3spubatch;

int PS3_SPUBatch_Init(void);
void PS3_SPUBatch_Shutdown(void);
int PS3_SPUBatch_Reserve(uint32_t capacity);
int PS3_SPUBatch_Available(uint32_t num_polys);
spubatch_key_t *PS3_SPUBatch_Key(uint32_t index);
int PS3_SPUBatch_Begin(uint64_t verts_ea, uint64_t out_ea, uint32_t out_cap,
    uint32_t out_io_off, uint32_t initial_color, uint32_t flag_modulated);
void PS3_SPUBatch_Feed(uint32_t num_polys, uint32_t num_verts);
int PS3_SPUBatch_Finish(uint32_t num_polys, uint32_t num_verts);
void PS3_SPUBatch_Cancel(void);
int PS3_SPUBatch_Streaming(void);
const spubatch_status_t *PS3_SPUBatch_Status(void);
const spubatch_record_t *PS3_SPUBatch_Records(void);
const uint32_t *PS3_SPUBatch_Order(void);

#endif
