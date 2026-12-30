/* Stands in for the lifter's per-game header in tests of ppu_fs.cpp. */
#pragma once
#include "../../ppu_context.h"
#ifdef __cplusplus
extern "C" {
#endif
uint64_t vm_read64(uint64_t ea);
void vm_write32(uint64_t ea, uint32_t value);
void vm_write64(uint64_t ea, uint64_t value);
#ifdef __cplusplus
}
#endif
