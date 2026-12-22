// The operating system's side of os.h.
#include "platform/os.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
#else
#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

#include <chrono>
#include <ctime>
#include <thread>

namespace os {

#ifdef _WIN32

uint64_t ticks() { LARGE_INTEGER c; QueryPerformanceCounter(&c); return uint64_t(c.QuadPart); }
uint64_t tick_rate() { static const uint64_t f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return uint64_t(x.QuadPart); }(); return f; }

void *alloc_pages(size_t bytes, bool executable)
{
	return VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, executable ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE);
}
void free_pages(void *p, size_t) { if (p) VirtualFree(p, 0, MEM_RELEASE); }

void *lib_open(const std::string &path, std::string &err)
{
	HMODULE h = LoadLibraryA(path.c_str());
	if (!h) err = "cannot load " + path + " (error " + std::to_string(GetLastError()) + ")";
	return h;
}
void *lib_symbol(void *lib, const char *name) { return reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(lib), name)); }
void lib_close(void *lib) { if (lib) FreeLibrary(static_cast<HMODULE>(lib)); }

void thread_raise_priority() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); }
bool pin_thread_to_core(int) { return false; }
void timer_resolution_fine() { timeBeginPeriod(1); }
void sleep_ms(unsigned ms) { Sleep(ms); }

LocalTime local_time()
{
	SYSTEMTIME t; GetLocalTime(&t);
	return {t.wYear, t.wMonth, t.wDay, t.wDayOfWeek, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds};
}

std::string exe_path()
{
	char buf[MAX_PATH * 2];
	const DWORD n = GetModuleFileNameA(nullptr, buf, DWORD(sizeof buf));
	return std::string(buf, n);
}

#else

uint64_t ticks()
{
	timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
}
uint64_t tick_rate() { return 1000000000ull; }

void *alloc_pages(size_t bytes, bool executable)
{
	// (no translator runs off Windows x86-64: executable memory is never asked for there, see CRUISN_X86_JIT)
	int prot = PROT_READ | PROT_WRITE;
	if (executable) prot |= PROT_EXEC;
	void *p = mmap(nullptr, bytes, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return p == MAP_FAILED ? nullptr : p;
}
void free_pages(void *p, size_t bytes) { if (p) munmap(p, bytes); }

void *lib_open(const std::string &path, std::string &err)
{
	void *h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
	if (!h) { const char *e = dlerror(); err = "cannot load " + path + (e ? std::string(" (") + e + ")" : std::string()); }
	return h;
}
void *lib_symbol(void *lib, const char *name) { return dlsym(lib, name); }
void lib_close(void *lib) { if (lib) dlclose(lib); }

void thread_raise_priority()
{
#if defined(__APPLE__)
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#elif defined(__ANDROID__)
	// an app may raise its own threads to the display's level (nice -8, Android's THREAD_PRIORITY_URGENT_DISPLAY) without
	// a permission: the emulation's threads then lose their cores less often to the system's work
	setpriority(PRIO_PROCESS, 0, -8);
#else
	// (raising a thread above the default needs privileges on Linux)
#endif
}
void timer_resolution_fine() {}
void sleep_ms(unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

bool pin_thread_to_core(int core)
{
#if defined(__linux__)
	cpu_set_t set;
	CPU_ZERO(&set);
	CPU_SET(core, &set);
	return sched_setaffinity(0, sizeof(set), &set) == 0;   // (0: the calling thread)
#else
	(void)core;
	return false;
#endif
}

LocalTime local_time()
{
	timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
	tm t; localtime_r(&ts.tv_sec, &t);
	return {t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_wday, t.tm_hour, t.tm_min, t.tm_sec, int(ts.tv_nsec / 1000000)};
}

std::string exe_path()
{
	std::string s;
#if defined(__APPLE__)
	uint32_t n = 0;
	_NSGetExecutablePath(nullptr, &n);
	std::string buf(n, '\0');
	if (_NSGetExecutablePath(buf.data(), &n) == 0) { char real[4096]; s = realpath(buf.c_str(), real) ? real : buf.c_str(); }
#else
	char buf[4096];
	const ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
	if (n > 0) s.assign(buf, size_t(n));
#endif
	return s;
}

#endif

std::string exe_dir()
{
	const std::string s = exe_path();
	const size_t slash = s.find_last_of("\\/");
	return slash == std::string::npos ? std::string() : s.substr(0, slash + 1);
}

}
