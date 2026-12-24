#ifndef PS3_ADDONS_H
#define PS3_ADDONS_H

#include "../doomtype.h"

// Reads <data root>/addons.lst. The file is set aside until PS3_Addons_BootDone,
// so an addon that crashes the boot is not loaded again at the next one.
void PS3_Addons_BootBegin(void);
void PS3_Addons_BootDone(void);

size_t PS3_Addons_Count(void);
const char *PS3_Addons_Path(size_t index);
boolean PS3_Addons_IsOn(const char *path);
// false: the list is full or could not be saved
boolean PS3_Addons_Set(const char *path, boolean on);

#endif
