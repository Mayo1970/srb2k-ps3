// MD5 sums of loaded files, kept between boots in <data root>/md5cache.txt.
// A sum is used only while the size and date of its file stay the same.

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "ps3_md5cache.h"
#include "ps3_platform.h"

#define CACHE_FILES 64
#define CACHE_PATH 256

typedef struct
{
	char path[CACHE_PATH]; // empty: unused
	ps3_filestamp_t stamp;
	UINT8 md5[16];
} cache_entry_t;

static cache_entry_t cache[CACHE_FILES];
static size_t cache_next; // overwritten next when the cache is full
static boolean cache_loaded;

static void cache_filename(char *out, size_t size)
{
	snprintf(out, size, "%s/md5cache.txt", ps3_data_root);
}

static boolean parse_md5(const char *text, UINT8 *md5)
{
	size_t i;
	unsigned int byte;

	if (strlen(text) != 32)
		return false;
	for (i = 0; i < 16; i++)
	{
		if (sscanf(text + i * 2, "%2x", &byte) != 1)
			return false;
		md5[i] = (UINT8)byte;
	}
	return true;
}

static void cache_load(void)
{
	char name[160], line[CACHE_PATH + 96], text[33];
	size_t count = 0;
	FILE *file;

	if (cache_loaded)
		return;
	cache_loaded = true;

	cache_filename(name, sizeof name);
	file = fopen(name, "r");
	if (!file)
		return;
	while (count < CACHE_FILES && fgets(line, sizeof line, file))
	{
		cache_entry_t *entry = &cache[count];

		if (strchr(line, '\n')
			&& sscanf(line, "%32[0-9a-f] %llu %lld %255[^\n]", text,
				&entry->stamp.size, &entry->stamp.mtime, entry->path) == 4
			&& parse_md5(text, entry->md5))
			count++;
		else
			entry->path[0] = '\0';
	}
	fclose(file);
	cache_next = count % CACHE_FILES;
}

static void cache_save(void)
{
	char name[160];
	size_t i, j;
	FILE *file;

	cache_filename(name, sizeof name);
	file = fopen(name, "w");
	if (!file)
		return;
	for (i = 0; i < CACHE_FILES; i++)
	{
		if (!cache[i].path[0])
			continue;
		for (j = 0; j < 16; j++)
			fprintf(file, "%02x", cache[i].md5[j]);
		fprintf(file, " %llu %lld %s\n", cache[i].stamp.size, cache[i].stamp.mtime, cache[i].path);
	}
	fclose(file);
}

static cache_entry_t *cache_entry(const char *filename)
{
	size_t i;

	cache_load();
	for (i = 0; i < CACHE_FILES; i++)
		if (cache[i].path[0] && !strcmp(cache[i].path, filename))
			return &cache[i];
	return NULL;
}

boolean PS3_MD5Cache_Stamp(const char *filename, ps3_filestamp_t *stamp)
{
	struct stat info;

	if (!filename[0] || strlen(filename) >= CACHE_PATH || strchr(filename, '\n'))
		return false;
	if (stat(filename, &info) != 0 || info.st_size <= 0 || info.st_mtime <= 0)
		return false;
	stamp->size = (unsigned long long)info.st_size;
	stamp->mtime = (long long)info.st_mtime;
	return true;
}

boolean PS3_MD5Cache_Find(const char *filename, const ps3_filestamp_t *stamp, UINT8 *md5)
{
	const cache_entry_t *entry = cache_entry(filename);

	if (!entry || entry->stamp.size != stamp->size || entry->stamp.mtime != stamp->mtime)
		return false;
	memcpy(md5, entry->md5, 16);
	return true;
}

void PS3_MD5Cache_Store(const char *filename, const ps3_filestamp_t *stamp, const UINT8 *md5)
{
	cache_entry_t *entry = cache_entry(filename);

	if (!entry)
	{
		entry = &cache[cache_next];
		cache_next = (cache_next + 1) % CACHE_FILES;
	}
	strcpy(entry->path, filename);
	entry->stamp = *stamp;
	memcpy(entry->md5, md5, 16);
	cache_save();
}

boolean PS3_MD5Cache_Drop(const char *filename)
{
	cache_entry_t *entry = cache_entry(filename);

	if (!entry)
		return false;
	entry->path[0] = '\0';
	cache_save();
	return true;
}
