#include <stdio.h>
#include <stdint.h>

#include <sys/memory.h>

#include "ps3_mem.h"
#include "ps3_platform.h"

#define PS3_MEM_RESERVE_MB 32u
#define PS3_MEM_PROBE_MAX_MB 256u
#define PS3_MEM_BYTES_PER_MB (1024u * 1024u)

static uint64_t probed_free_bytes;
static uint64_t allocation_budget_bytes;
static volatile int64_t zone_bytes;
static volatile int64_t lua_bytes;
static volatile int64_t external_bytes;


// An aligned 64-bit load is atomic on PPC64; avoid the sync barriers of a locked add.
static int64_t atomic_read(volatile int64_t *value)
{
	return *value;
}

static void atomic_adjust(volatile int64_t *value, int64_t delta)
{
	__sync_add_and_fetch(value, delta);
}

static unsigned probe_free_user_mem_mb(void)
{
	unsigned low = 1;
	unsigned high = PS3_MEM_PROBE_MAX_MB;
	unsigned best = 0;

	while (low <= high)
	{
		unsigned mid = low + (high - low) / 2;
		sys_mem_container_t container;
		size_t size = (size_t)mid * PS3_MEM_BYTES_PER_MB;
#ifdef PS3_DEBUG
		char message[96];
		snprintf(message, sizeof(message), "[mem] probe allocation request=%lu bytes",
			(unsigned long)size);
		ps3_log(message);
#endif

		if (sysMemContainerCreate(&container, size) == 0)
		{
			sysMemContainerDestroy(container);
			best = mid;
			low = mid + 1;
		}
		else
			high = mid - 1;
	}

	return best;
}

void ps3_mem_init(void)
{
	char message[160];
	unsigned free_mb = probe_free_user_mem_mb();
	uint64_t reserve_bytes = (uint64_t)PS3_MEM_RESERVE_MB * PS3_MEM_BYTES_PER_MB;

	probed_free_bytes = (uint64_t)free_mb * PS3_MEM_BYTES_PER_MB;
	allocation_budget_bytes = probed_free_bytes > reserve_bytes
		? probed_free_bytes - reserve_bytes : 0;
	zone_bytes = 0;
	lua_bytes = 0;
	external_bytes = 0;

	snprintf(message, sizeof message,
		"PS3 memory: free user memory=%u MB, allocation budget after %u MB reserve=%llu MB",
		free_mb, PS3_MEM_RESERVE_MB,
		(unsigned long long)(allocation_budget_bytes / PS3_MEM_BYTES_PER_MB));
	printf("%s\n", message);
	ps3_log(message);
}

static uint64_t used_bytes(void)
{
	return ps3_mem_get_zone_bytes() + ps3_mem_get_lua_bytes() + ps3_mem_get_external_bytes();
}

int ps3_mem_can_alloc(size_t size)
{
	uint64_t used = used_bytes();

	if (atomic_read(&zone_bytes) < 0 || atomic_read(&lua_bytes) < 0)
		return 0;
	return used <= allocation_budget_bytes
		&& (uint64_t)size <= allocation_budget_bytes - used;
}

void ps3_mem_charge(int64_t delta)
{
	atomic_adjust(&zone_bytes, delta);
}

void ps3_mem_charge_lua(int64_t delta)
{
	atomic_adjust(&lua_bytes, delta);
}

void ps3_mem_charge_external(int64_t delta)
{
	atomic_adjust(&external_bytes, delta);
}

uint64_t ps3_mem_get_zone_bytes(void)
{
	int64_t value = atomic_read(&zone_bytes);
	return value > 0 ? (uint64_t)value : 0;
}

uint64_t ps3_mem_get_lua_bytes(void)
{
	int64_t value = atomic_read(&lua_bytes);
	return value > 0 ? (uint64_t)value : 0;
}

uint64_t ps3_mem_get_external_bytes(void)
{
	int64_t value = atomic_read(&external_bytes);
	return value > 0 ? (uint64_t)value : 0;
}

uint64_t ps3_mem_get_probe_bytes(void)
{
	return probed_free_bytes;
}

uint64_t ps3_mem_get_budget_bytes(void)
{
	return allocation_budget_bytes;
}

uint64_t ps3_mem_get_available_bytes(void)
{
	uint64_t used = used_bytes();

	return used < allocation_budget_bytes ? allocation_budget_bytes - used : 0;
}
