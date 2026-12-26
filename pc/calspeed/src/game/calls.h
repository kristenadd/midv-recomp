#pragma once
#include "rt.h"
namespace game {
struct Entry { uint32_t address; const char *name, *ret; uint64_t (*fn)(const Args &); };
extern const Entry kEntries[];
extern const int kEntryCount;
const Entry *find(uint32_t address);
const Entry *find(const char *name);
}
