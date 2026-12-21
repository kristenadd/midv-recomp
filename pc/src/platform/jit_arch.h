// CRUISN_X86_JIT: 1 only where the run-time translators (tms320c3x_jit.cpp, adsp2100_jit.hxx) can run - Windows on
// x86-64, whose calling convention and member pointers their code is written for. Everywhere else the processors run
// the static program (the recompiled C++ of tools/recomp) and the interpreter for what it lacks; nothing is translated.
#pragma once

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#define CRUISN_X86_JIT 1
#else
#define CRUISN_X86_JIT 0
#endif
