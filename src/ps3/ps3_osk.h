#ifndef SRB2_PS3_OSK_H
#define SRB2_PS3_OSK_H

#include "../doomtype.h"
#include <ppu-types.h>

typedef enum
{
	PS3_OSK_CONSOLE,
	PS3_OSK_CHAT,
	PS3_OSK_MENU
} ps3_osk_mode_t;

void PS3_OSK_Init(void);
void PS3_OSK_Shutdown(void);
boolean PS3_OSK_IsOpen(void);
boolean PS3_OSK_Open(ps3_osk_mode_t mode, const char *title,
	const char *initial_text, INT32 max_length);
void PS3_OSK_SysutilCallback(u64 status, u64 param);

#endif
