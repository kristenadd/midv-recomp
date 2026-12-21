// Tiny sampling profiler for development (headless tool): samples the instruction pointer of the calling thread from a helper
// thread and prints the hottest source lines / functions using the PDB. Enable with PROFILE=1 in cruisn_headless.
// With `stacks` set before start() each sample also holds the callers (the thread's stack unwound while it is stopped), and
// the report has a third list: the share of the samples each function is in, itself or through what it called.
#pragma once

#ifndef _WIN32
// (the sampling profiler reads the program database: Windows only. Elsewhere use the system's profiler - Instruments,
// perf, simpleperf - which needs nothing from the program.)
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
using DWORD64 = uint64_t;
class SampleProfiler
{
public:
	bool stacks = false;
	std::function<std::string(DWORD64)> name_unknown;
	void start() { std::fprintf(stderr, "PROFILE: the sampling profiler is Windows only%c", 10); }
	void stop_and_report(int = 40, FILE * = stderr) {}
};
#else

#include <windows.h>
#include <dbghelp.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "dbghelp.lib")

class SampleProfiler
{
public:
	void start()
	{
		DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &m_target, 0, FALSE, DUPLICATE_SAME_ACCESS);
		m_run = true;
		m_thread = std::thread([this] {
			while (m_run)
			{
				Sleep(1);
				if (SuspendThread(m_target) == DWORD(-1)) continue;
				CONTEXT c{};
				c.ContextFlags = stacks ? CONTEXT_CONTROL | CONTEXT_INTEGER : CONTEXT_CONTROL;
				if (GetThreadContext(m_target, &c))
				{
					m_samples.push_back(c.Rip);
					if (stacks)
					{
						// (the callers: the unwind tables of the code the thread is in; translated code without tables ends the walk)
						for (int depth = 0; depth < kDepth; depth++)
						{
							DWORD64 base = 0;
							PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
							if (fe)
							{
								void *handler_data = nullptr; DWORD64 establisher = 0;
								RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fe, &c, &handler_data, &establisher, nullptr);
							}
							else
							{
								if (c.Rsp < 0x10000 || IsBadReadPtr(reinterpret_cast<const void *>(c.Rsp), 8)) break;
								c.Rip = *reinterpret_cast<const DWORD64 *>(c.Rsp); c.Rsp += 8;
							}
							if (c.Rip < 0x10000) break;
							m_callers.push_back(c.Rip);
						}
						m_callers.push_back(0);
					}
				}
				ResumeThread(m_target);
			}
		});
	}

	void stop_and_report(int top = 40, FILE *out = stderr)
	{
		m_run = false;
		if (m_thread.joinable()) m_thread.join();
		HANDLE proc = GetCurrentProcess();
		SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
		SymInitialize(proc, nullptr, TRUE);
		std::map<std::string, size_t> by_line, by_func, by_stack;
		std::map<std::string, std::map<std::string, size_t>> by_caller;
		std::map<DWORD64, std::string> names;
		auto name_of = [&](DWORD64 a) -> const std::string & {
			auto it = names.find(a);
			if (it != names.end()) return it->second;
			char buf[sizeof(SYMBOL_INFO) + 256];
			SYMBOL_INFO *sym = reinterpret_cast<SYMBOL_INFO *>(buf);
			sym->SizeOfStruct = sizeof(SYMBOL_INFO);
			sym->MaxNameLen = 255;
			DWORD64 disp = 0;
			return names[a] = SymFromAddr(proc, a, &disp, sym) ? sym->Name : name_unknown ? name_unknown(a) : "?";
		};
		size_t at = 0;
		for (DWORD64 a : m_samples)
		{
			const std::string fn = name_of(a);
			if (stacks)
			{
				std::vector<std::string> in{fn};
				// (who called it: the first caller that is another function - a chunk of translated code calls itself)
				bool first = true;
				for (; at < m_callers.size() && m_callers[at]; at++)
				{
					in.push_back(name_of(m_callers[at]));
					if (first && in.back() != fn) { first = false; by_caller[fn][in.back()]++; }
				}
				at++;
				std::sort(in.begin(), in.end());
				in.erase(std::unique(in.begin(), in.end()), in.end());
				for (const std::string &s : in) by_stack[s]++;
			}
			by_func[fn]++;
			IMAGEHLP_LINE64 line{};
			line.SizeOfStruct = sizeof(line);
			DWORD ld = 0;
			if (SymGetLineFromAddr64(proc, a, &ld, &line))
			{
				std::string f = line.FileName;
				size_t p = f.find_last_of("\\/");
				by_line[(p == std::string::npos ? f : f.substr(p + 1)) + ":" + std::to_string(line.LineNumber) + "  " + fn]++;
			}
		}
		auto dump = [&](const char *title, std::map<std::string, size_t> &m) {
			std::vector<std::pair<size_t, std::string>> v;
			for (auto &kv : m) v.push_back({kv.second, kv.first});
			std::sort(v.rbegin(), v.rend());
			std::fprintf(out, "---- %s (%zu samples)\n", title, m_samples.size());
			for (int i = 0; i < top && i < int(v.size()); i++)
				std::fprintf(out, "%6.2f%%  %s\n", 100.0 * double(v[size_t(i)].first) / double(m_samples.size()), v[size_t(i)].second.c_str());
		};
		dump("by function", by_func);
		dump("by source line", by_line);
		if (stacks) dump("by function, with what it called", by_stack);
		if (stacks)
		{
			// the callers of the functions with the most samples of their own
			std::vector<std::pair<size_t, std::string>> v;
			for (auto &kv : by_func) v.push_back({kv.second, kv.first});
			std::sort(v.rbegin(), v.rend());
			std::fprintf(out, "---- called by\n");
			for (size_t i = 0; i < v.size() && i < 30; i++)
			{
				std::vector<std::pair<size_t, std::string>> c;
				for (auto &kv : by_caller[v[i].second]) c.push_back({kv.second, kv.first});
				std::sort(c.rbegin(), c.rend());
				std::fprintf(out, "%s:", v[i].second.c_str());
				for (size_t k = 0; k < c.size() && k < 5; k++) std::fprintf(out, "  %.0f%% %s", 100.0 * double(c[k].first) / double(v[i].first), c[k].second.c_str());
				std::fprintf(out, "\n");
			}
		}
	}

	std::function<std::string(DWORD64)> name_unknown;   // a name for an address without a symbol (translated code)
	bool stacks = false;                                // each sample with its callers

private:
	HANDLE m_target = nullptr;
	std::atomic<bool> m_run{false};
	std::thread m_thread;
	std::vector<DWORD64> m_samples;
	std::vector<DWORD64> m_callers;   // (per sample: the return addresses from the innermost out, then 0)
	static constexpr int kDepth = 48;
};
#endif
