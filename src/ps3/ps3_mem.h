#ifndef PS3_MEM_H
#define PS3_MEM_H

#include <stddef.h>
#include <stdint.h>

void ps3_mem_init(void);
int ps3_mem_can_alloc(size_t size);
void ps3_mem_charge(int64_t delta);
void ps3_mem_charge_lua(int64_t delta);
// Large heap buffers outside the zone and Lua; counted in the budget but never purged.
void ps3_mem_charge_external(int64_t delta);
uint64_t ps3_mem_get_zone_bytes(void);
uint64_t ps3_mem_get_lua_bytes(void);
uint64_t ps3_mem_get_external_bytes(void);
uint64_t ps3_mem_get_probe_bytes(void);
uint64_t ps3_mem_get_budget_bytes(void);
uint64_t ps3_mem_get_available_bytes(void);

#endif
