// Makes a recompiled module when the package is built (tools/recomp/README.md, recompile.cmake):
//
//   cruisn_mkmodule --generator <cruisn_headless.exe> --zig <zig.exe> --src <src folder> --rom <zip> --ver <version>
//                   --out <module.dll> --work <folder> [--cache <folder>]
//
// The headless machine runs the version from the ROMs and writes its code as C++, Zig compiles and links it
// (src/platform/recomp_make.cpp: what a game program does when it has to make a module itself).
#include "platform/recomp_make.h"

#include <cstdio>
#include <cstring>
#include <string>

int main(int argc, char **argv)
{
	RecompTools tools;
	std::string rom, ver, out, work, cache;
	for (int i = 1; i + 1 < argc; i += 2)
	{
		const std::string k = argv[i], v = argv[i + 1];
		if (k == "--generator") tools.generator = v;
		else if (k == "--zig") tools.zig = v;
		else if (k == "--src") tools.src = v;
		else if (k == "--rom") rom = v;
		else if (k == "--ver") ver = v;
		else if (k == "--out") out = v;
		else if (k == "--work") work = v;
		else if (k == "--cache") cache = v;   // (the compiler's own libraries, made once; default: beside the work folder)
		else if (k == "--compiler") tools.compiler = v;           // (not Windows: the C++ compiler, default c++)
		else if (k == "--target-flags") tools.target_flags = v;   // (not Windows: what the compiler is told besides)
	}
#ifdef _WIN32
	const bool need_zig = true;
#else
	const bool need_zig = false;
#endif
	if (tools.generator.empty() || (need_zig && tools.zig.empty()) || tools.src.empty() || rom.empty() || ver.empty() || out.empty() || work.empty())
	{
		std::fprintf(stderr, "usage: cruisn_mkmodule --generator <exe> --zig <zig.exe> --src <folder> --rom <zip> --ver <version> --out <dll> --work <folder>\n");
		return 2;
	}
	// (backslashes: the paths go into Windows command lines)
	if (cache.empty()) cache = work + "-zig-cache";
#ifdef _WIN32
	for (std::string *p : {&tools.generator, &tools.zig, &tools.src, &rom, &out, &work, &cache}) for (char &c : *p) if (c == '/') c = '\\';
#endif
	RecompBuildStep ui;
	std::string last;
	ui.say = [&](const std::string &t) {
		const size_t feed = t.find('\n');
		const std::string line = t.substr(feed == std::string::npos ? 0 : feed + 1);
		if (line != last) { std::printf("  %s: %s\n", ver.c_str(), line.c_str()); std::fflush(stdout); last = line; }
	};
	std::string log;
	// the native schedule: the versions the package offers (Cruis'n USA 4.5, Cruis'n World) run on it
	const RecompMade made = recomp_make(tools, rom, ver, 3, out, work, cache, ui, log);
	std::printf("%s: %s\n", ver.c_str(), log.c_str());
	return made == RecompMade::Yes ? 0 : 1;
}
