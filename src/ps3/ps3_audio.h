#ifndef PS3_AUDIO_H
#define PS3_AUDIO_H

#include "../doomtype.h"

#define PS3_AUDIO_RATE 48000
#define PS3_AUDIO_BLOCK_FRAMES 256

boolean PS3_Audio_Init(void (*mix_block)(INT16 *stereo, UINT32 frames));
void PS3_Audio_Shutdown(void);

#endif
