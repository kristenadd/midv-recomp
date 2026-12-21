// exact.py in C++ (no Python packages needed): the replay's pictures against MAME's, frame by frame.
//   mamecmp_exact <ours dir> <mame dir> <from> <to> <out prefix> [clean]
// Prints the same RESULT line as exact.py; writes <out>_sample.png and, for up to three of the worst frames that differ
// (at least 30 frames apart), <out>_f<frame>.png: ours | MAME | where they differ (red).
#include "video/png_io.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {
struct Pic { int w = 0, h = 0; std::vector<uint8_t> rgb; };

bool load(const std::string &path, Pic &p, int max_h = 1 << 30)
{
	std::vector<uint8_t> rgba;
	if (!png_read_rgba(path, p.w, p.h, rgba)) return false;
	p.h = std::min(p.h, max_h);   // (MAME adds the lamps below the picture)
	p.rgb.resize(size_t(p.w) * p.h * 3);
	for (size_t i = 0, n = size_t(p.w) * p.h; i < n; i++) for (int c = 0; c < 3; c++) p.rgb[i * 3 + c] = rgba[i * 4 + c];
	return true;
}
std::string name(const std::string &dir, int f) { char t[32]; std::snprintf(t, sizeof t, "/f%06d.png", f); return dir + t; }
bool pair(const std::string &a_dir, const std::string &b_dir, int f, Pic &a, Pic &b)
{
	return load(name(a_dir, f), a) && load(name(b_dir, f), b, a.h);
}
}

int main(int argc, char **argv)
{
	if (argc < 6) { std::fprintf(stderr, "usage: mamecmp_exact <ours dir> <mame dir> <from> <to> <out prefix> [clean]\n"); return 2; }
	const std::string a_dir = argv[1], b_dir = argv[2], out = argv[5];
	const int f0 = std::atoi(argv[3]), f1 = std::atoi(argv[4]);
	const bool clean = argc > 6 && std::string(argv[6]) == "clean";
	std::vector<std::pair<int, long>> bad;
	int n = 0, blank = 0, changes = 0;
	Pic last;
	bool have_last = false;
	for (int f = f0; f < f1; f++)
	{
		Pic a, b;
		if (!pair(a_dir, b_dir, f, a, b)) continue;
		n++;
		blank += std::all_of(b.rgb.begin(), b.rgb.end(), [](uint8_t v) { return v == 0; }) ? 1 : 0;
		if (!have_last || b.w != last.w || b.h != last.h || b.rgb != last.rgb) changes++;
		last = b; have_last = true;
		if (a.w != b.w || a.h != b.h) { bad.push_back({f, long(a.w) * a.h}); continue; }
		long d = 0;
		for (size_t i = 0, px = size_t(a.w) * a.h; i < px; i++)
			d += a.rgb[i * 3] != b.rgb[i * 3] || a.rgb[i * 3 + 1] != b.rgb[i * 3 + 1] || a.rgb[i * 3 + 2] != b.rgb[i * 3 + 2];
		if (d) bad.push_back({f, d});
	}
	auto worst = bad;
	std::stable_sort(worst.begin(), worst.end(), [](auto &x, auto &y) { return x.second > y.second; });
	std::vector<int> picked;
	for (auto &[f, d] : worst)
	{
		if (picked.size() >= 3) break;
		if (std::all_of(picked.begin(), picked.end(), [&](int p) { return std::abs(f - p) > 30; })) picked.push_back(f);
	}
	for (int f : picked)
	{
		Pic a, b;
		if (!pair(a_dir, b_dir, f, a, b) || a.w != b.w || a.h != b.h) continue;
		const int W = a.w * 3;
		std::vector<uint8_t> o(size_t(W) * a.h * 4, 255);
		for (int y = 0; y < a.h; y++)
			for (int x = 0; x < a.w; x++)
			{
				const size_t i = (size_t(y) * a.w + x) * 3;
				const bool diff = a.rgb[i] != b.rgb[i] || a.rgb[i + 1] != b.rgb[i + 1] || a.rgb[i + 2] != b.rgb[i + 2];
				for (int c = 0; c < 3; c++)
				{
					o[(size_t(y) * W + x) * 4 + c] = a.rgb[i + c];
					o[(size_t(y) * W + a.w + x) * 4 + c] = b.rgb[i + c];
					o[(size_t(y) * W + 2 * a.w + x) * 4 + c] = diff ? (c == 0 ? 255 : 0) : uint8_t(a.rgb[i + c] / 4);
				}
			}
		png_write_rgba(out + "_f" + std::to_string(f) + ".png", W, a.h, o.data());
	}
	{
		Pic s;
		if (load(name(b_dir, f0 + (f1 - f0) * 3 / 4), s))
		{
			std::vector<uint8_t> o(size_t(s.w) * s.h * 4, 255);
			for (size_t i = 0, px = size_t(s.w) * s.h; i < px; i++) for (int c = 0; c < 3; c++) o[i * 4 + c] = s.rgb[i * 3 + c];
			png_write_rgba(out + "_sample.png", s.w, s.h, o.data());
		}
	}
	std::string res = out.substr(out.find_last_of("/\\") + 1);
	std::printf("RESULT %s: frames %d, different pictures in MAME's sequence %d, black %d, NOT EQUAL %zu", res.c_str(), n, changes, blank, bad.size());
	if (!bad.empty())
	{
		std::printf(", worst [");
		for (size_t i = 0; i < std::min<size_t>(5, worst.size()); i++) std::printf("%s(%d, %ld)", i ? ", " : "", worst[i].first, worst[i].second);
		std::printf("], first [");
		for (size_t i = 0; i < std::min<size_t>(5, bad.size()); i++) std::printf("%s(%d, %ld)", i ? ", " : "", bad[i].first, bad[i].second);
		std::printf("]");
	}
	std::printf("\n");
	if (clean)
		for (int f = f0; f < f1; f++) { std::remove(name(a_dir, f).c_str()); std::remove(name(b_dir, f).c_str()); }
	return 0;
}
