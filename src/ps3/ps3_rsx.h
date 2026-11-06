#ifndef PS3_RSX_H
#define PS3_RSX_H

#include <stddef.h>
#include <stdint.h>

#include <rsx/rsx.h>

#define RSX_FB_COUNT 3

extern const void *ps3_rsx_io_base;
extern size_t ps3_rsx_io_size;

void PS3_RSX_Init(void);
void PS3_RSX_Shutdown(void);
void PS3_RSX_BeginFrame(void);
void PS3_RSX_EndFrame(void);
void PS3_RSX_WaitIdle(void);
uint32_t PS3_RSX_GetDisplayWidth(void);
uint32_t PS3_RSX_GetDisplayHeight(void);
uint32_t PS3_RSX_GetCurrentFramebuffer(void);
uint32_t PS3_RSX_GetRefreshRate(void);
gcmContextData *PS3_RSX_GetContext(void);

#endif
