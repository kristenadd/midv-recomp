// diff <ram image> <syms.txt> <rounds> <function[,arg...]>... : runs the original's functions in the interpreter from a moment
// of the game; each time it enters one that was ported, the port runs on a copy of the memory first and the two are compared.
#include "../src/game/calls.h"
#include "../src/game/game.h"
#include "../src/game/host.h"
#include "mips.h"
#include "test.h"
#include <csetjmp>
#include <csignal>
#include <sys/time.h>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>
using namespace game;
namespace game { std::vector<Note> *g_notes = nullptr; }
static uint64_t s_time = 100000000;
static uint64_t micros() { return s_time++; }
static W arg(Mips &m, int k) { return k < 4 ? W(longlong(m.r[4 + k])) : W(m.ld<int32_t>(uint32_t(m.r[29]) + 16 + 4 * uint32_t(k - 4))); }
static void ret(Mips &m, W v) { if (uint64_t(v.v) >> 32) m.w(2, v.v); else m.w32(2, uint32_t(v.v)); }
typedef void (*Hook)(Mips &);
static const std::pair<const char *, Hook> kHooks[] = {
#include "hooks.inc"
};
static std::unordered_map<uint32_t, Hook> s_hooks;
static std::unordered_map<uint32_t, const Entry *> s_ported;
struct Stat { int runs = 0, bad = 0, skipped = 0; std::string first; };
static std::map<std::string, Stat> s_stat;
static int s_limit = 6; static std::string s_only; static int s_depth = 0; static bool s_verbose = false;
struct Stuck {};
static sigjmp_buf s_out; static void on_alarm(int) { siglongjmp(s_out, 1); }
static void timer(int ms) { itimerval v{}; v.it_value.tv_usec = ms * 1000; setitimer(ITIMER_REAL, &v, nullptr); }
static int s_idles = 0;
static void on_idle() { if (++s_idles > 200000) throw Stuck(); }
static std::set<uint32_t> s_quiet;
static bool quiet(uint32_t a)
{
	return (a >= 0x801112e8 && a < 0x80111960) || (a >= 0x8047a46c && a < 0x8047a4e0) || a == k_bg_time || a == k_fg_time || (a >= 0x80459380 && a < 0x80459ce0) || a == 0x803d8d5c || a == 0x803d8d10 || a == k_MsgY || s_quiet.count(a);
}
static bool on_jump(Mips &m)
{
	const uint32_t at = m.pc;
	const auto h = s_hooks.find(at);
	if (h != s_hooks.end()) { const uint32_t sp = g_sp; h->second(m); g_sp = sp; return true; }
	const auto e = s_ported.find(at);
	if (e == s_ported.end()) return false;
	Stat &st = s_stat[e->second->name];
	if (st.runs + st.skipped >= s_limit || (!s_only.empty() && s_only != e->second->name)) return false;
	// the port, on a copy
	st.runs++;
	const uint32_t sp = uint32_t(m.r[29]);
	Args a{}; for (int i = 0; i < 10; i++) a.i[i] = arg(m, i).v;
	a.f[0] = m.s(12); a.f[1] = m.s(14);
	std::unique_ptr<uint8_t[]> copy(new uint8_t[kRamSize]);
	std::memcpy(copy.get(), m.ram, kRamSize);
	const uint64_t t0 = s_time, seed = rand_state(); const Host host0 = g_host;
	std::vector<Note> *outer = g_notes, mine, theirs; uint64_t v = 0; volatile bool stuck = false;
	g_ram = copy.get(); g_sp = sp; g_notes = &mine; s_idles = 0;
	if (!sigsetjmp(s_out, 1)) { timer(400); try { v = e->second->fn(a); } catch (Stuck &) { stuck = true; } } else stuck = true;
	timer(0);
	const uint64_t seed1 = rand_state();
	// the original, whose calls are looked at too
	g_ram = m.ram; g_sp = sp; g_notes = &theirs; s_time = t0; rand_state() = seed; g_host = host0;
	const uint32_t ra = uint32_t(m.r[31]); uint64_t keep[32]; std::memcpy(keep, m.r, sizeof keep);
	const uint64_t c0 = m.count;
	s_depth++;
	do { m.step(); } while (!(m.pc == ra && uint32_t(m.r[29]) == sp) && m.count - c0 < 400000000ull);
	s_depth--;
	g_notes = outer; if (outer) outer->insert(outer->end(), theirs.begin(), theirs.end());
	std::string why; char b[200];
	if (stuck) why = "waits for ever";
	int n = 0;
	for (uint32_t i = 0; i < kRamSize && n < 6; i += 4)
	{
		uint32_t x, y; std::memcpy(&x, m.ram + i, 4); std::memcpy(&y, copy.get() + i, 4);
		const uint32_t q = 0x80000000u + i;
		if (x == y || (q >= sp - 0x10000 && q < sp + 0x30) || quiet(q)) continue;
		float fx, fy; std::memcpy(&fx, &x, 4); std::memcpy(&fy, &y, 4);
		std::snprintf(b, sizeof b, " [%08x] %08x/%08x (%g/%g)", q, x, y, double(fx), double(fy)); why += b; n++;
	}
	if (mine.size() != theirs.size()) { std::snprintf(b, sizeof b, " calls %zu/%zu", theirs.size(), mine.size()); why += b; }
	for (size_t i = 0; i < std::min(mine.size(), theirs.size()); i++) if (!(mine[i] == theirs[i]))
	{
		std::snprintf(b, sizeof b, " call %zu %s/%s", i, theirs[i].name, mine[i].name); why += b;
		for (size_t k = 0; k < std::min(mine[i].v.size(), theirs[i].v.size()); k++) if (mine[i].v[k] != theirs[i].v[k]) { std::snprintf(b, sizeof b, " #%zu %08x/%08x", k, theirs[i].v[k], mine[i].v[k]); why += b; break; }
		break;
	}
	if (seed1 != rand_state()) why += " rand";
	const std::string sig = e->second->ret;
	if (sig == "float" ? uint32_t(m.f[0]) != uint32_t(v) : sig == "bool" ? (m.r[2] != 0) != (v != 0) : sig != "void" && uint32_t(m.r[2]) != uint32_t(v)) { std::snprintf(b, sizeof b, " returns %08x/%08x", sig == "float" ? uint32_t(m.f[0]) : uint32_t(m.r[2]), uint32_t(v)); why += b; }
	if (!why.empty()) { st.bad++; if (st.first.empty()) { st.first = why; if (s_verbose) { std::snprintf(b, sizeof b, " a0 %08x a1 %08x a2 %08x a3 %08x f12 %g f14 %g ra %08x", uint32_t(keep[4]), uint32_t(keep[5]), uint32_t(keep[6]), uint32_t(keep[7]), double(a.f[0]), double(a.f[1]), ra); st.first += b; } } }
	// (pc is at ra already: the hook's caller sets it there again)
	return true;
}
int main(int argc, char **argv)
{
	if (argc < 5) return 1;
	std::vector<uint8_t> ram(kRamSize);
	{ std::ifstream f(argv[1], std::ios::binary); f.read(reinterpret_cast<char *>(ram.data()), kRamSize); }
	std::map<std::string, uint32_t> sym; { std::ifstream f(argv[2]); std::string l; while (std::getline(f, l)) { char n[256]; unsigned a, z, t; char x[16], y[16]; if (std::sscanf(l.c_str(), "%x %x %u %15s %15s %255s", &a, &z, &t, x, y, n) == 6) sym.emplace(n, a); } }
	for (const auto &h : kHooks) { const auto i = sym.find(h.first); if (i != sym.end()) s_hooks[i->second] = h.second; else std::fprintf(stderr, "no symbol %s\n", h.first); }
	for (int i = 0; i < kEntryCount; i++) if (!s_hooks.count(kEntries[i].address)) s_ported[kEntries[i].address] = &kEntries[i];
	if (const char *l = std::getenv("LIMIT")) s_limit = std::atoi(l);
	if (const char *l = std::getenv("ONLY")) { s_only = l; s_verbose = true; }
	cs::Disk disk; std::string err; disk.open(std::getenv("DISK") ? std::getenv("DISK") : "../build-csnative/disk/fs", err);
	g_host.disk = &disk; g_host.micros = micros; g_host.idle = on_idle; g_ram = ram.data(); hold_ticks(true);
	std::signal(SIGALRM, on_alarm);
	Mips m; m.ram = ram.data(); m.hook = on_jump;
	if (const char *w = std::getenv("WATCH")) m.watch = uint32_t(std::strtoul(w, nullptr, 16));
	for (int round = 0; round < std::atoi(argv[3]); round++)
	{
		for (int k = 4; k < argc; k++)
		{
			std::string a = argv[k], n = a.substr(0, a.find(',')); m.w32(29, kStackTop - 0x100); g_sp = uint32_t(m.r[29]);
			for (int i = 4; a.find(',') != std::string::npos; i++) { a = a.substr(a.find(',') + 1); m.w32(i, uint32_t(std::strtoul(a.c_str(), nullptr, 0))); }
			const Entry *e = find(n.c_str()); const uint32_t at = e ? e->address : sym.count(n) ? sym[n] : uint32_t(std::strtoul(n.c_str(), nullptr, 16));
			m.run(at, 3000000000ull);
		}
		s_time += 33333; G(int, k_frame_ctr) = 2; G(int, k___real_eer_rtc) = G(int, k___real_eer_rtc) + 2;
	}
	int good = 0, bad = 0;
	for (const auto &s : s_stat) { if (s.second.bad) { bad++; std::printf("%-26s %d of %d:%s\n", s.first.c_str(), s.second.bad, s.second.runs, s.second.first.substr(0, s_verbose ? 2000 : 300).c_str()); } else good++; }
	std::printf("%d functions agree, %d differ\n", good, bad);
}
