// Loading a recompiled module: the game's program made from the user's ROMs on the program's first start and compiled by
// the shipped compiler into a DLL (tools/recomp, cruisn_rc_module.cpp). Its blocks are added to the ones compiled into
// the program; the cores use them from the next block they make.
#pragma once

#include <string>

// loads the DLL and registers its blocks; false (and why in `err`) when it is not a module of this program
bool recomp_load_module(const std::string &dll, std::string &err);
// (one already loaded: h, a handle of dlopen)
bool recomp_use_module(void *h, const std::string &name, std::string &err);
