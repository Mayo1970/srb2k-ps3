#ifndef PS3_MD5CACHE_H
#define PS3_MD5CACHE_H

#include "../doomtype.h"

typedef struct
{
	unsigned long long size;
	long long mtime;
} ps3_filestamp_t;

// false: the file has no usable size and date, so its MD5 must not be cached
boolean PS3_MD5Cache_Stamp(const char *filename, ps3_filestamp_t *stamp);
boolean PS3_MD5Cache_Find(const char *filename, const ps3_filestamp_t *stamp, UINT8 *md5);
// Take the stamp before hashing, so a file that changes meanwhile is hashed again next time.
void PS3_MD5Cache_Store(const char *filename, const ps3_filestamp_t *stamp, const UINT8 *md5);
// Forgets one file; false if it was not cached.
boolean PS3_MD5Cache_Drop(const char *filename);

#endif
