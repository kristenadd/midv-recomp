// Making a recompiled module (tools/recomp/README.md): the game's program read from the ROMs by the headless machine,
// written as C++, compiled and linked by Zig into a DLL. Used when the package is built (tools/recomp/mkmodule.cpp: the
// modules that come with the programs) and by a game program that finds no module for its ROM set (recomp_build.cpp).
#pragma once

#include <functional>
#include <string>

struct RecompBuildStep
{
	std::function<void(const std::string &)> say;   // what is being done (the loading picture: two lines, a line feed between them)
	std::function<bool()> idle;                     // called while waiting; false: give up (the window was closed)
};

struct RecompTools
{
	std::string generator;   // the headless machine (cruisn_headless.exe / compiler\cruisn_recompile.exe)
	std::string zig;         // zig.exe
	std::string src;         // the folder with the processor cores' sources (src, or compiler\src)
	// (every platform but Windows: the system's C++ compiler instead of Zig, and what it is told besides - an Android
	//  build's target and sysroot, say. The module is a shared library for the platform the compiler makes code for.)
	std::string compiler = "c++";
	std::string target_flags;
};

enum class RecompMade { Yes, GivenUp, Failed };

// Makes the module of `version` from `rom_zip` at `dll`. `steady`: the schedule the game runs with. Work files go to
// `work` (removed when it succeeds or is given up, kept with its logs when it fails), the compiler's own libraries to
// `cache` (made once). `log` says what failed.
RecompMade recomp_make(const RecompTools &tools, const std::string &rom_zip, const std::string &version, int steady,
                       const std::string &dll, const std::string &work, const std::string &cache, const RecompBuildStep &ui, std::string &log);
