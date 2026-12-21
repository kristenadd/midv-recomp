// The recompiled program's side of the TMS320C3x core (tools/recomp, tms320c3x_recomp.cpp): C++ made from the user's
// ROMs when the program is built, one function per block. A set registers itself when the program starts; a block is used
// where the translator would make a block of the same length from the same words.
//
// (A file of its own: the generated files include the core a second time under another name - a copy of the interpreter
// whose handlers the compiler can put into the blocks - and see these declarations before that, under the real name.)
#pragma once

#include <cstddef>
#include <cstdint>

#include "cpu/recomp_layout.h"

// the members the recompiled blocks use (their places are the module's layout check, recomp_layout)
#define C3X_RC_LAYOUT(X) X(m_pc) X(m_r) X(m_icount) X(m_delayed) X(m_irq_pending) X(m_is_lopower) X(m_bus) X(hook_filter) \
	X(m_jit_ipage) X(m_jit_pagegen) X(m_jit_codepage) X(on_xf0) X(on_xf1) X(on_hook) X(m_jit_blocks) X(m_jit_wpage)

class tms320c3x_device;
template <unsigned> struct c3x_recomp_part;

// A block's function returns the block to go on with (its function, as a void *), or nullptr for the run loop. state: [0]
// the index the translator's tables know the block by, [1] the page's write count when it was last compared with memory
// (the translator's genp); both 0 until the block is used, and again after every flush of the blocks.
using C3xRecompFn = void *(*)(tms320c3x_device *);
// mask: nullptr, or per word the bits that must be the same (a word a patch of the settings may change in its low 16
// bits: the block reads them from memory)
// part: the block's second function, which runs its instructions from one (`from`) up to another (`to`, not included) -
// a single instruction at the end of a time slice, the rest of a block, a block cut short (nullptr: there is none);
// delay: the delayed branch whose three following instructions end the block (-1 none): a run begins at or before it
// and is never cut inside the four.
using C3xRecompPartFn = void (*)(tms320c3x_device *, int from, int to);
struct C3xRecompBlock { uint32_t pc; uint32_t count; const uint32_t *words; C3xRecompFn fn; uint32_t *state; const uint32_t *mask; C3xRecompPartFn part; int delay; };
// layout: the layout of the program's CPU object the set was made for (recomp_layout)
struct C3xRecompSet { const char *name; const C3xRecompBlock *blocks; size_t count; C3xRecompSet *next; uint32_t layout; };
void c3x_recomp_register(C3xRecompSet *set);
const C3xRecompSet *c3x_recomp_sets();
