#ifndef PS3_FILEWRITER_H
#define PS3_FILEWRITER_H

#include <stddef.h>

#include "../doomtype.h"

void PS3_FileWriter_Init(void);
// false: not queued, the caller must write synchronously
boolean PS3_FileWriter_Write(const char *name, const void *data, size_t length);
size_t PS3_FileWriter_Read(const char *name, UINT8 **buffer, INT32 tag);
boolean PS3_FileWriter_Exists(const char *name);
// Drains the queue (max 10 s) and stops the worker; later writes go synchronous
void PS3_FileWriter_Flush(void);

#endif
