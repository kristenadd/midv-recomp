// The few things the machines need from the operating system, the same on every platform the program is built for
// (Windows, macOS, Linux, Android). Everything here is small and has no state of its own; os.cpp holds the bodies.
#pragma once

#include "platform/jit_arch.h"

#include <cstddef>
#include <cstdint>
#include <string>
#if defined(_MSC_VER)
#include <intrin.h>
#endif


namespace os {

// a monotonic clock: ticks() counts at tick_rate() a second
uint64_t ticks();
uint64_t tick_rate();
inline double seconds() { return double(ticks()) / double(tick_rate()); }

// memory a translator writes code into (executable) or the static program keeps counters in (not executable)
void *alloc_pages(size_t bytes, bool executable);
void free_pages(void *p, size_t bytes);

// a library loaded at run time (a recompiled module): nullptr and a message in `err` when it cannot be loaded
void *lib_open(const std::string &path, std::string &err);
void *lib_symbol(void *lib, const char *name);
void lib_close(void *lib);

// the calling thread made one the system prefers (the sound board's worker)
void thread_raise_priority();

// the calling thread kept on one core (Linux and Android: the cabinet's busy threads each on a core of their own, as
// Keisho runs there); false where the system does not offer it or refuses
bool pin_thread_to_core(int core);

// the shortest wait the system can do, made as short as it goes (Windows: 1 ms timer resolution; elsewhere nothing to do)
void timer_resolution_fine();

void sleep_ms(unsigned ms);

// the wall clock in the local time zone (the boards' real-time clocks)
struct LocalTime { int year, month, day, day_of_week, hour, minute, second, millisecond; };   // month 1..12, day_of_week 0 = Sunday
LocalTime local_time();

// the running program's file, and its folder with a trailing separator
std::string exe_path();
std::string exe_dir();

// a hint to the processor that the thread is spinning
inline void cpu_relax()
{
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
	_mm_pause();
#elif defined(_MSC_VER) && defined(_M_ARM64)
	__yield();
#elif defined(__x86_64__) || defined(__i386__)
	__builtin_ia32_pause();
#elif defined(__aarch64__)
	__asm__ __volatile__("yield");
#endif
}

}
