#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/mutex.h>
#include <sys/thread.h>

#include "../i_system.h"
#include "../z_zone.h"
#include "ps3_filewriter.h"
#include "ps3_mem.h"

#define FW_MAX_ENTRIES 32
#define FW_PATH_SIZE 256
#define FW_PRIORITY 1200
#define FW_STACK 0x10000
#define FW_POLL_US 2000
#define FW_FLUSH_POLLS 5000

enum
{
	FW_QUEUED,
	FW_BUSY
};

typedef struct
{
	char path[FW_PATH_SIZE];
	UINT8 *data;
	size_t length;
	UINT8 state;
} fw_entry_t;

static fw_entry_t queue[FW_MAX_ENTRIES];
static unsigned int queue_head;
static unsigned int queue_count;
static unsigned int failed_writes;
static int running;
static int stop_requested;
static int thread_started;
static sys_mutex_t fw_mutex;
static sys_ppu_thread_t fw_thread;

// Caller holds fw_mutex. Newest first so a read sees the latest queued data.
static int find_last_locked(const char *name)
{
	unsigned int i;

	for (i = queue_count; i > 0; i--)
	{
		unsigned int index = (queue_head + i - 1) % FW_MAX_ENTRIES;
		if (strcmp(queue[index].path, name) == 0)
			return (int)index;
	}
	return -1;
}

static void fw_worker(void *argument)
{
	(void)argument;

	for (;;)
	{
		char path[FW_PATH_SIZE];
		const UINT8 *data;
		size_t length;
		FILE *file;
		size_t written;
		boolean ok = false;

		sysMutexLock(fw_mutex, 0);
		if (queue_count == 0)
		{
			int done = stop_requested;
			sysMutexUnlock(fw_mutex);
			if (done)
				break;
			usleep(FW_POLL_US);
			continue;
		}
		queue[queue_head].state = FW_BUSY;
		strcpy(path, queue[queue_head].path);
		data = queue[queue_head].data;
		length = queue[queue_head].length;
		sysMutexUnlock(fw_mutex);

		file = fopen(path, "w+b");
		if (file)
		{
			written = fwrite(data, 1, length, file);
			fclose(file);
			ok = (written == length);
		}

		sysMutexLock(fw_mutex, 0);
		free(queue[queue_head].data);
		ps3_mem_charge_external(-(int64_t)queue[queue_head].length);
		memset(&queue[queue_head], 0, sizeof queue[queue_head]);
		queue_head = (queue_head + 1) % FW_MAX_ENTRIES;
		queue_count--;
		if (!ok)
			failed_writes++;
		sysMutexUnlock(fw_mutex);
	}

	sysThreadExit(0);
}

void PS3_FileWriter_Init(void)
{
	sys_mutex_attr_t attr;

	if (thread_started)
		return;

	sysMutexAttrInitialize(attr);
	if (sysMutexCreate(&fw_mutex, &attr) != 0)
		return;

	stop_requested = 0;
	if (sysThreadCreate(&fw_thread, fw_worker, NULL, FW_PRIORITY, FW_STACK,
		THREAD_JOINABLE, "kartsave") != 0)
		return;

	thread_started = 1;
	sysMutexLock(fw_mutex, 0);
	running = 1;
	sysMutexUnlock(fw_mutex);
}

boolean PS3_FileWriter_Write(const char *name, const void *data, size_t length)
{
	UINT8 *copy;
	int index;

	if (strlen(name) >= FW_PATH_SIZE)
		return false;
	if (!ps3_mem_can_alloc(length))
		return false;

	copy = malloc(length ? length : 1);
	if (!copy)
		return false;
	memcpy(copy, data, length);

	sysMutexLock(fw_mutex, 0);
	if (!running)
	{
		sysMutexUnlock(fw_mutex);
		free(copy);
		return false;
	}

	index = find_last_locked(name);
	if (index >= 0 && queue[index].state == FW_QUEUED)
	{
		ps3_mem_charge_external((int64_t)length - (int64_t)queue[index].length);
		free(queue[index].data);
		queue[index].data = copy;
		queue[index].length = length;
	}
	else
	{
		unsigned int slot;

		if (queue_count == FW_MAX_ENTRIES)
		{
			sysMutexUnlock(fw_mutex);
			free(copy);
			return false;
		}
		slot = (queue_head + queue_count) % FW_MAX_ENTRIES;
		strcpy(queue[slot].path, name);
		queue[slot].data = copy;
		queue[slot].length = length;
		queue[slot].state = FW_QUEUED;
		queue_count++;
		ps3_mem_charge_external((int64_t)length);
	}
	sysMutexUnlock(fw_mutex);
	return true;
}

size_t PS3_FileWriter_Read(const char *name, UINT8 **buffer, INT32 tag)
{
	UINT8 *buf;
	size_t length;
	int index;

	sysMutexLock(fw_mutex, 0);
	index = find_last_locked(name);
	if (index < 0)
	{
		sysMutexUnlock(fw_mutex);
		return 0;
	}
	length = queue[index].length;
	sysMutexUnlock(fw_mutex);

	// Z_Malloc may call I_Error, which calls Flush and takes fw_mutex; allocate unlocked.
	buf = Z_Malloc(length + 1, tag, NULL);

	sysMutexLock(fw_mutex, 0);
	index = find_last_locked(name);
	if (index < 0 || queue[index].length != length)
	{
		sysMutexUnlock(fw_mutex);
		Z_Free(buf);
		return 0;
	}
	memcpy(buf, queue[index].data, length);
	sysMutexUnlock(fw_mutex);

	buf[length] = 0;
	*buffer = buf;
	return length;
}

boolean PS3_FileWriter_Exists(const char *name)
{
	boolean found;

	sysMutexLock(fw_mutex, 0);
	found = (find_last_locked(name) >= 0);
	sysMutexUnlock(fw_mutex);
	return found;
}

void PS3_FileWriter_Flush(void)
{
	unsigned int polls;
	unsigned int failed;
	boolean empty = false;
	u64 result;

	if (!thread_started)
		return;

	sysMutexLock(fw_mutex, 0);
	running = 0;
	stop_requested = 1;
	sysMutexUnlock(fw_mutex);

	for (polls = 0; polls < FW_FLUSH_POLLS; polls++)
	{
		sysMutexLock(fw_mutex, 0);
		empty = (queue_count == 0);
		sysMutexUnlock(fw_mutex);
		if (empty)
			break;
		usleep(FW_POLL_US);
	}

	sysMutexLock(fw_mutex, 0);
	empty = (queue_count == 0);
	failed = failed_writes;
	failed_writes = 0;
	sysMutexUnlock(fw_mutex);

	// Joining with writes still pending could block on a stalled disk; the worker exits by itself.
	if (empty)
		sysThreadJoin(fw_thread, &result);
	else
		I_OutputMsg("PS3 file writer: timed out with queued writes pending\n");
	thread_started = 0;

	if (failed)
		I_OutputMsg("PS3 file writer: %u queued write(s) failed\n", failed);
}
