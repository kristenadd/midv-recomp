// The native sound player beside the emulated sound board: the same banks, the same commands, the samples compared.
//   dcscmp <folder of SOUND> <boot rom> [first sound] [last sound] [frames]      every sound of the banks alone
//   dcscmp <folder> <rom> engine|mix|stream
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <functional>
#include <memory>
#include <algorithm>
#define private public   // (the tests look inside)
#include "../src/dcs.h"
#include "audio/dcs2.h"
#undef private

using Bytes = std::vector<uint8_t>;
static Bytes slurp(const std::string &p) { Bytes b; if (FILE *f = std::fopen(p.c_str(), "rb")) { std::fseek(f, 0, SEEK_END); b.resize(size_t(std::ftell(f))); std::rewind(f); if (std::fread(b.data(), 1, b.size(), f) != b.size()) b.clear(); std::fclose(f); } else { std::fprintf(stderr, "no %s\n", p.c_str()); std::exit(1); } return b; }

struct Board
{
	std::vector<uint16_t> rom; std::unique_ptr<Dcs2> d; std::vector<int16_t> out; double rate = 0; std::vector<uint16_t> replies;
	explicit Board(const Bytes &r) : rom(0x8000)
	{
		for (size_t i = 0; i < r.size() && i < rom.size(); i++) rom[i] = r[i];
		d = std::make_unique<Dcs2>(rom.data(), rom.size(), Dcs2::Variant::Ram2115); d->polling_offset = 0x39c0;
		d->on_audio = [this](const int16_t *s, int n, double x) { rate = x; out.insert(out.end(), s, s + 2 * n); };
		d->reset_w(0); run(1000); d->reset_w(1);
	}
	void run(double cycles) { d->advance(cycles); take(); }
	void take() { if (!d->output_empty()) { replies.push_back(d->data_r()); d->ack_w(); } }
	bool put(uint16_t w) { for (int i = 0; i < 200000 && !(d->control_r() & 0x800); i++) run(50); if (!(d->control_r() & 0x800)) return false; d->data_w(w); return true; }
	void quiet_run(double cycles) { run(cycles); }
	int get() { for (int i = 0; i < 400000 && replies.empty(); i++) run(50); if (replies.empty()) return -1; const int r = replies.front(); replies.erase(replies.begin()); return r; }
	void dm(const Bytes &b, int from, int to) { put(0x1a); put(uint16_t(from)); put(uint16_t(to)); put(1); for (int i = 0; i <= to - from; i++) put(uint16_t(size_t(2 * i + 1) < b.size() ? b[2 * i] << 8 | b[2 * i + 1] : 0)); get(); if (int r = get(); r != 10) std::printf("dm %x: %x\n", from, r); }
	void pm(const Bytes &b, int from, int to) { put(0x1a); put(uint16_t(from)); put(uint16_t(to)); put(0); for (int i = 0; i <= to - from; i++) { put(uint16_t(b[3 * i] << 8 | b[3 * i + 1])); put(b[3 * i + 2]); } get(); if (int r = get(); r != 10) std::printf("pm %x: %x\n", from, r); }
};

struct Ram
{
	std::vector<uint16_t> &w; uint32_t cmd = 2, data = 0x2010; std::vector<std::pair<int, std::string>> firsts;
	void raw(const Bytes &b, int slot) { const uint32_t n = uint32_t(b.size() / 2), e = data + n - 1; uint16_t *t = &w[0x2000 + 4 * slot]; t[0] = data & 0x3ff; t[1] = uint16_t(data >> 10); t[2] = e & 0x3ff; t[3] = uint16_t(e >> 10); for (uint32_t i = 0; i < n; i++) w[data++] = uint16_t(b[2 * i] | b[2 * i + 1] << 8); }
	void bank(const Bytes &b, const std::string &name)
	{
		const int n = b[0x80] | b[0x81] << 8; firsts.push_back({int(cmd / 2), name});
		for (int i = 0; i < n; i++) { const uint8_t *p = &b[0x86 + 4 * i]; const uint32_t o = uint32_t(p[0] | p[1] << 8 | p[2] << 16 | p[3] << 24) + data * 2; w[cmd++] = uint16_t(o >> 16); w[cmd++] = uint16_t(o); }
		for (size_t i = 0x86 + size_t(4 * n); i + 1 < b.size(); i += 2) w[data++ & 0xfffff] = uint16_t(b[i] << 8 | b[i + 1]);
	}
};

struct Pair
{
	cs::Dcs mine; Board board; std::vector<int16_t> out;
	Pair(const Bytes &rom, const std::string &dir) : board(rom) { const Bytes t = slurp(dir + "/dm_ext.bin"); mine.tables(t.data(), t.size()); }
	void frames(int n) { int16_t b[480]; for (int i = 0; i < n; i++) { mine.render(b); out.insert(out.end(), b, b + 480); board.run(16e6 * 240 / 31250); } }
	void cmd(uint16_t a, uint16_t b, uint16_t c) { board.put(a); board.put(b); board.put(c); }
	void cmd(uint16_t a, uint16_t b) { board.put(a); board.put(b); }
	void clear() { out.clear(); board.out.clear(); board.replies.clear(); }
	// the two outputs: where they start and how far apart they are
	void compare(const char *what)
	{
		auto first = [](const std::vector<int16_t> &v) { size_t i = 0; while (i < v.size() && !v[i]) i++; return i & ~size_t(1); };
		const std::vector<int16_t> &a = out, &b = board.out; const size_t fa = first(a), fb = first(b);
		if (fa >= a.size() && fb >= b.size()) { std::printf("%-24s silent\n", what); return; }
		// the shift which fits best near the first sounds
		long best = 0; double least = 1e30; const long guess = long(fb) - long(fa);
		for (long d = guess - 4; d <= guess + 4; d += 2) { double e = 0; for (size_t i = fa; i < std::min(a.size(), fa + 2000); i++) { const long j = long(i) + d; const double y = j >= 0 && j < long(b.size()) ? b[size_t(j)] : 0; e += (a[i] - y) * (a[i] - y); } if (e < least) least = e, best = d; }
		size_t n = 0, off = 0, at = size_t(-1); int worst = 0; double e = 0, p = 0; int loud = 0;
		for (size_t i = fa; i < a.size(); i++) { const long j = long(i) + best; if (j < 0 || j >= long(b.size())) break; const int x = a[i], y = b[size_t(j)], q = std::abs(x - y); n++; if (q) { off++; if (at == size_t(-1)) at = i - fa; } worst = std::max(worst, q); e += double(q) * q; p += double(y) * y; loud = std::max(loud, std::abs(y)); }
		std::printf("%-24s %s  shift %ld  samples %zu  different %zu (first %ld)  worst %d  loudest %d  error/signal %.2g\n", what, !off ? "SAME" : "    ", best / 2, n, off, long(at) / 2, worst, loud, p ? std::sqrt(e / p) : 0.0);
	}
};

int main(int argc, char **argv)
{
	if (argc < 3) return 2;
	const std::string dir = argv[1], mode = argc > 3 ? argv[3] : "1"; Pair p(slurp(argv[2]), dir);
	printf("boot: %x\n", p.board.get());
	Board &b = p.board; b.dm(slurp(dir + "/dm_ext.bin"), 0x800, 0x37ff); b.dm(slurp(dir + "/dm_int.bin"), 0x3800, 0x39ff); b.pm(slurp(dir + "/_comp.bin"), 0x2800, 0x37ff); b.pm(slurp(dir + "/_osys.bin"), 0, 0x3ff);
	b.put(0x2a); printf("start: %x\n", b.get());
	Ram r{p.mine.ram}; int k = 0;
	for (const char *n : {"englo3", "engmed2", "enghi5", "newtest"}) r.raw(slurp(dir + "/" + n + ".raw"), k++);
	for (const char *n : {"carcrsh1", "carfx", "fx2", "fx3", "fx4", "copintro", "hwy1", "monterey"}) r.bank(slurp(dir + "/" + n + ".bnk"), n);
	for (auto &f : r.firsts) printf("%s from %d; ", f.second.c_str(), f.first);
	printf("%d sounds, %u words\n", int(r.cmd / 2), r.data);
	b.put(0x55d0); b.put(0); b.put(0); b.put(uint16_t((r.data - 1) >> 16)); b.put(uint16_t(r.data - 1)); for (uint32_t i = 0; i < r.data; i++) b.put(p.mine.ram[i]); printf("banks: %x\n", b.get());
	b.run(16e6 / 10);
	b.put(0x55aa); b.put(0xff00); p.mine.master(0xff); p.frames(20); printf("rate %.2f\n", b.rate);
	auto play = [&](int s, int vol, int pan, int prio) { p.cmd(uint16_t(s), uint16_t(vol << 8 | pan), uint16_t(prio)); return p.mine.play(s, vol, pan, prio); };
	if (mode == "engine")
	{
		for (int rpm : {0, 30, 63, 64, 100, 127, 160, 200, 255}) { p.cmd(0x55e0, uint16_t(0xc0 | rpm << 8), 0x40); p.mine.engine(0, rpm, 0xc0, 0x40); if (rpm == 0) p.clear(); p.frames(60); p.compare(("engine to " + std::to_string(rpm)).c_str()); }
		p.cmd(0x55e3, 0x80 | 100 << 8, 0x20); p.mine.engine(3, 100, 0x80, 0x20); p.frames(60); p.compare("another"); p.cmd(0x55e4, 0x80 | 180 << 8, 0xc0); p.mine.engine(4, 180, 0x80, 0xc0); p.frames(60); p.compare("and another");
	}
	else if (mode == "mix")
	{
		p.clear(); for (int i = 0; i < 12; i++) { play(1 + i * 7, 0xff - i * 10, 20 * i, i); p.frames(12); } p.frames(150); p.compare("mix");
	}
	else
	{
		const int from = std::atoi(mode.c_str()), to = argc > 4 ? std::atoi(argv[4]) : int(r.cmd / 2) - 1, n = argc > 5 ? std::atoi(argv[5]) : 130;
		for (int s = std::max(1, from); s <= to; s++) { p.cmd(0, 0, 0); p.mine.reset(); p.frames(8); p.clear(); const uint16_t t = play(s, 0xff, 0x7f, 1); p.frames(n); char w[64]; std::snprintf(w, sizeof w, "sound %d voices %03x", s, t); p.compare(w); }
	}
	if (const char *o = std::getenv("DUMP")) { std::string q = o; for (int i = 0; i < 2; i++) if (FILE *f = std::fopen((q + (i ? "b.raw" : "a.raw")).c_str(), "wb")) { const auto &v = i ? p.board.out : p.out; std::fwrite(v.data(), 2, v.size(), f); std::fclose(f); } }
	return 0;
}
