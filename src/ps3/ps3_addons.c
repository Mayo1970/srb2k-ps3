// Addons turned on in the Addons menu, loaded again at every boot.

#include <stdio.h>
#include <string.h>

#include "ps3_addons.h"
#include "ps3_platform.h"

#define LIST_FILES 128
#define LIST_PATH 512

static char list[LIST_FILES][LIST_PATH];
static size_t list_count;
static boolean list_aside;

static void list_filename(char *out, size_t size, const char *name)
{
	snprintf(out, size, "%s/%s", ps3_data_root, name);
}

static boolean list_save(void)
{
	char name[160];
	boolean ok = true;
	size_t i;
	FILE *file;

	list_filename(name, sizeof name, "addons.lst");
	file = fopen(name, "w");
	if (!file)
		return false;
	for (i = 0; i < list_count; i++)
		if (fprintf(file, "%s\n", list[i]) < 0)
			ok = false;
	if (fclose(file) != 0)
		ok = false;
	return ok;
}

static size_t list_find(const char *path)
{
	size_t i;

	for (i = 0; i < list_count; i++)
		if (!strcmp(list[i], path))
			break;
	return i;
}

void PS3_Addons_BootBegin(void)
{
	char name[160], aside[160], line[LIST_PATH + 2];
	FILE *file;

	list_count = 0;
	list_filename(name, sizeof name, "addons.lst");
	file = fopen(name, "r");
	if (!file)
		return;
	while (list_count < LIST_FILES && fgets(line, sizeof line, file))
	{
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] && strlen(line) < LIST_PATH && list_find(line) == list_count)
			strcpy(list[list_count++], line);
	}
	fclose(file);
	if (!list_count)
		return;

	list_filename(aside, sizeof aside, "addons_failed.lst");
	remove(aside);
	list_aside = rename(name, aside) == 0;
}

void PS3_Addons_BootDone(void)
{
	char name[160], aside[160];

	if (!list_aside)
		return;
	list_aside = false;
	list_filename(name, sizeof name, "addons.lst");
	list_filename(aside, sizeof aside, "addons_failed.lst");
	if (rename(aside, name) != 0 && list_save())
		remove(aside);
}

size_t PS3_Addons_Count(void)
{
	return list_count;
}

const char *PS3_Addons_Path(size_t index)
{
	return list[index];
}

boolean PS3_Addons_IsOn(const char *path)
{
	return list_find(path) < list_count;
}

boolean PS3_Addons_Set(const char *path, boolean on)
{
	size_t i = list_find(path);

	if (on == (i < list_count))
		return true;
	if (on)
	{
		if (list_count >= LIST_FILES || strlen(path) >= LIST_PATH)
			return false;
		strcpy(list[list_count++], path);
	}
	else
	{
		list_count--;
		memmove(list[i], list[i + 1], (list_count - i) * sizeof list[0]);
	}
	return list_save();
}
