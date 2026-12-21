// The layout check of a recompiled module (tools/recomp): a number made of the places of the members a core's blocks
// use and of the object's size. The program computes it for its object; a generated file computes it for its copy of
// the core, with the compiler that builds the module - so a module made on one machine for another (the Android build,
// 32-bit, made on a 64-bit Mac) fits when the sources are the same, and is refused when they are not.
#pragma once

#include <cstddef>
#include <cstdint>

namespace rc_layout {
constexpr uint32_t kSeed = 2166136261u;
inline uint32_t mix(uint32_t h, uint32_t v)
{
	for (int i = 0; i < 4; i++) { h ^= (v >> (8 * i)) & 0xffu; h *= 16777619u; }
	return h;
}
}
