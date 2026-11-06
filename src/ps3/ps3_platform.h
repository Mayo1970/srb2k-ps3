#ifndef SRB2_PS3_PLATFORM_H
#define SRB2_PS3_PLATFORM_H

// newlib buffers FILE streams in 1 KB, one lv2 read each; whole-file scans use this instead.
#define PS3_SEQUENTIAL_READ_BUFFER (256 * 1024)

extern char ps3_data_root[];
const char *PS3_CACertPath(int report_if_missing);
void PS3_ProcessSysutil(void);
void PS3_SetMainThread(void);
int PS3_OnMainThread(void);

#ifdef PS3_DEBUG
void ps3_log(const char *message);
#else
#define ps3_log(message) ((void)0)
#endif

#endif
