// The recompiled program of the DCS sound board's ADSP-2105 (tools/recomp, adsp2100_recomp.cpp): C++ made from the user's
// ROMs when the program is built, one function per block, registered when the program starts. A block is used where the
// translator would make a block from the same words with the same ends of DO UNTIL loops in it (adsp2100_jit.hxx).
//
// (A file of its own: the generated files include the core a second time under another name and see these declarations
// before that, under the real name.)
#pragma once

#include <cstddef>
#include <cstdint>

#include "cpu/recomp_layout.h"

// the members the recompiled blocks use (their places are the module's layout check, recomp_layout)
#define ADSP_RC_LAYOUT(X) X(m_pc) X(m_ppc) X(m_loop) X(m_astat) X(m_idle) X(m_core) X(m_icount) X(m_condition_table) X(m_jit_break) \
	X(m_bus) X(m_i) X(m_chip_type) X(on_sport_tx) X(on_sport_rx) X(on_timer_enable) X(m_jit_blocks) X(m_jit_loopend)

class adsp21xx_device;
template <unsigned> struct adsp_recomp_part;

// loopmask: bit k set when the address pc + k is the end of a DO UNTIL loop (the translator tests the loop there)
// part: the block's second function, which runs its instructions from one (`from`) up to another (`to`, not included):
// the single instruction at the end of a time slice, the rest of a block
struct AdspRecompBlock { uint32_t pc; uint32_t count; uint32_t loopmask; const uint32_t *words; void (*fn)(adsp21xx_device *); void (*part)(adsp21xx_device *, int from, int to); };
// layout: the layout of the program's CPU object the set was made for (recomp_layout)
struct AdspRecompSet { const char *name; const AdspRecompBlock *blocks; size_t count; AdspRecompSet *next; uint32_t layout; };
void adsp_recomp_register(AdspRecompSet *set);
const AdspRecompSet *adsp_recomp_sets();
