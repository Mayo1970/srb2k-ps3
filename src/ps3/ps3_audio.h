#ifndef PS3_AUDIO_H
#define PS3_AUDIO_H

#include "../doomtype.h"
#include "spu/spu_mix_shared.h"

#define PS3_AUDIO_RATE SPUMIX_RATE
#define PS3_AUDIO_BLOCK_FRAMES SPUMIX_BLOCK_FRAMES

boolean PS3_Audio_Init(void);
void PS3_Audio_Shutdown(void);
volatile spumix_ctrl_t *PS3_Audio_Ctrl(void);
volatile const spumix_status_t *PS3_Audio_Status(void);
spumix_cmd_t *PS3_Audio_Cmds(void);
INT16 *PS3_Audio_MusicFifo(void);

#endif
