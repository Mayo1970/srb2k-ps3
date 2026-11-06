#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/thread.h>
#include <sys/mutex.h>
#include <sys/cond.h>

#include "../i_threads.h"
#include "../i_system.h"

#define PS3_THREAD_PRIORITY 1500
#define PS3_THREAD_STACK_SIZE (256u * 1024u)

typedef struct ps3_thread_s
{
	sys_ppu_thread_t id;
	I_thread_fn entry;
	void *userdata;
	char name[8];
	struct ps3_thread_s *next;
} ps3_thread_t;

typedef struct ps3_mutex_s
{
	I_mutex *anchor;
	sys_mutex_t id;
	struct ps3_mutex_s *next;
} ps3_mutex_t;

typedef struct ps3_cond_s
{
	I_cond *anchor;
	sys_cond_t id;
	sys_mutex_t mutex;
	struct ps3_cond_s *next;
} ps3_cond_t;

static sys_mutex_t creation_mutex;
static ps3_thread_t *threads;
static ps3_mutex_t *mutexes;
static ps3_cond_t *conditions;
static volatile int threads_running;
static int threads_started;
static sys_ppu_thread_t ps3_main_thread_id;
static int ps3_main_thread_set;

static void lock_creation(void)
{
	if (sysMutexLock(creation_mutex, 0) != 0)
		I_Error("PS3 thread registry mutex lock failed");
}

static void unlock_creation(void)
{
	if (sysMutexUnlock(creation_mutex) != 0)
		I_Error("PS3 thread registry mutex unlock failed");
}

static void thread_main(void *argument)
{
	ps3_thread_t *thread = argument;
	ps3_thread_t **cursor;

	thread->entry(thread->userdata);

	if (__sync_fetch_and_add(&threads_running, 0))
	{
		lock_creation();
		if (__sync_fetch_and_add(&threads_running, 0)
			&& sysThreadDetach(thread->id) == 0)
		{
			for (cursor = &threads; *cursor; cursor = &(*cursor)->next)
			{
				if (*cursor == thread)
				{
					*cursor = thread->next;
					free(thread);
					break;
				}
			}
		}
		unlock_creation();
	}

	// A PSL1GHT thread entry must not return; it has no exit trampoline.
	sysThreadExit(0);
}

static ps3_mutex_t *get_mutex(I_mutex *anchor)
{
	ps3_mutex_t *entry;
	sys_mutex_attr_t attributes;
	int result;

	// Fast path: the handle is published after a barrier and never changes until shutdown.
	entry = *(void *volatile *)anchor;
	if (entry)
		return entry;

	lock_creation();
	if (*anchor)
	{
		entry = *anchor;
		unlock_creation();
		return entry;
	}

	entry = calloc(1, sizeof *entry);
	if (!entry)
	{
		unlock_creation();
		I_Error("PS3 mutex allocation failed");
	}

	sysMutexAttrInitialize(attributes);
	attributes.attr_recursive = SYS_MUTEX_ATTR_RECURSIVE;
	result = sysMutexCreate(&entry->id, &attributes);
	if (result != 0)
	{
		free(entry);
		unlock_creation();
		I_Error("PS3 mutex creation failed: %d", result);
	}

	entry->anchor = anchor;
	entry->next = mutexes;
	mutexes = entry;
	__sync_synchronize();
	*anchor = entry;
	unlock_creation();
	return entry;
}

static ps3_cond_t *find_condition(I_cond *anchor)
{
	ps3_cond_t *entry;

	for (entry = conditions; entry; entry = entry->next)
		if (entry->anchor == anchor)
			return entry;
	return NULL;
}

static ps3_cond_t *get_condition(I_cond *anchor, I_mutex mutex_id)
{
	ps3_cond_t *entry;
	ps3_mutex_t *mutex = mutex_id;
	sys_cond_attr_t attributes;
	int result;
	if (!mutex)
		I_Error("PS3 condition requires an initialized mutex");

	lock_creation();
	entry = find_condition(anchor);
	if (entry)
	{
		unlock_creation();
		return entry;
	}

	entry = calloc(1, sizeof *entry);
	if (!entry)
	{
		unlock_creation();
		I_Error("PS3 condition allocation failed");
	}

	sysCondAttrInitialize(attributes);
	attributes.attr_pshared = 0;
	result = sysCondCreate(&entry->id, mutex->id, &attributes);
	if (result != 0)
	{
		free(entry);
		unlock_creation();
		I_Error("PS3 condition creation failed: %d", result);
	}

	entry->anchor = anchor;
	entry->mutex = mutex->id;
	entry->next = conditions;
	conditions = entry;
	*anchor = entry;
	unlock_creation();
	return entry;
}

void PS3_SetMainThread(void)
{
	sysThreadGetId(&ps3_main_thread_id);
	ps3_main_thread_set = 1;
}

int PS3_OnMainThread(void)
{
	sys_ppu_thread_t self;

	if (!ps3_main_thread_set)
		return 1;
	sysThreadGetId(&self);
	return self == ps3_main_thread_id;
}

void I_start_threads(void)
{
	sys_mutex_attr_t attributes;

	if (threads_started)
		return;

	sysMutexAttrInitialize(attributes);
	if (sysMutexCreate(&creation_mutex, &attributes) != 0)
	{
		fprintf(stderr, "PS3 thread registry mutex creation failed\n");
		exit(1);
	}

	threads = NULL;
	mutexes = NULL;
	conditions = NULL;
	__sync_lock_test_and_set(&threads_running, 1);
	threads_started = 1;
}

void I_stop_threads(void)
{
	ps3_thread_t *thread, *next_thread;
	ps3_mutex_t *mutex, *next_mutex;
	ps3_cond_t *condition, *next_condition;

	if (!threads_started)
		return;

	__sync_lock_test_and_set(&threads_running, 0);
	lock_creation();
	for (condition = conditions; condition; condition = condition->next)
		sysCondBroadcast(condition->id);
	thread = threads;
	unlock_creation();

	for (; thread; thread = next_thread)
	{
		next_thread = thread->next;
		sysThreadJoin(thread->id, NULL);
		free(thread);
	}
	threads = NULL;

	for (condition = conditions; condition; condition = next_condition)
	{
		next_condition = condition->next;
		sysCondDestroy(condition->id);
		if (condition->anchor)
			*condition->anchor = NULL;
		free(condition);
	}
	conditions = NULL;

	for (mutex = mutexes; mutex; mutex = next_mutex)
	{
		next_mutex = mutex->next;
		sysMutexDestroy(mutex->id);
		if (mutex->anchor)
			*mutex->anchor = NULL;
		free(mutex);
	}
	mutexes = NULL;

	sysMutexDestroy(creation_mutex);
	threads_started = 0;
}

void I_spawn_thread(const char *name, I_thread_fn entry, void *userdata)
{
	ps3_thread_t *thread;
	int result;

	if (!threads_started)
		I_start_threads();
	thread = calloc(1, sizeof *thread);
	if (!thread)
		I_Error("PS3 thread allocation failed");
	thread->entry = entry;
	thread->userdata = userdata;
	snprintf(thread->name, sizeof thread->name, "%s", name ? name : "srb2");

	lock_creation();
	if (!__sync_fetch_and_add(&threads_running, 0))
	{
		unlock_creation();
		free(thread);
		return;
	}
	thread->next = threads;
	threads = thread;
	result = sysThreadCreate(&thread->id, thread_main, thread,
		PS3_THREAD_PRIORITY, PS3_THREAD_STACK_SIZE, THREAD_JOINABLE, thread->name);
	if (result != 0)
	{
		threads = thread->next;
		unlock_creation();
		free(thread);
		I_Error("PS3 thread creation failed: %d", result);
	}
	unlock_creation();
}

int I_thread_is_stopped(void)
{
	return !__sync_fetch_and_add(&threads_running, 0);
}

void I_lock_mutex(I_mutex *anchor)
{
	ps3_mutex_t *entry;

	if (!threads_started)
		I_start_threads();
	entry = get_mutex(anchor);
	if (sysMutexLock(entry->id, 0) != 0)
		I_Error("PS3 user mutex lock failed");
}

void I_unlock_mutex(I_mutex id)
{
	ps3_mutex_t *entry = id;

	if (entry && sysMutexUnlock(entry->id) != 0)
		I_Error("PS3 user mutex unlock failed");
}

void I_hold_cond(I_cond *anchor, I_mutex mutex_id)
{
	ps3_cond_t *condition;
	if (!threads_started)
		I_start_threads();
	condition = get_condition(anchor, mutex_id);
	if (sysCondWait(condition->id, 0) != 0)
		I_Error("PS3 condition wait failed");
}

void I_wake_one_cond(I_cond *anchor)
{
	ps3_cond_t *condition;
	if (!threads_started)
		return;
	lock_creation();
	condition = find_condition(anchor);
	if (condition)
		sysCondSignal(condition->id);
	unlock_creation();
}

void I_wake_all_cond(I_cond *anchor)
{
	ps3_cond_t *condition;
	if (!threads_started)
		return;
	lock_creation();
	condition = find_condition(anchor);
	if (condition)
		sysCondBroadcast(condition->id);
	unlock_creation();
}
