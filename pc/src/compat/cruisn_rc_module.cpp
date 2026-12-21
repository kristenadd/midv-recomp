// The runtime of a recompiled module (tools/recomp): the program's code made from the user's ROMs on its first start,
// compiled by the shipped compiler into a DLL together with this file. The generated files register their blocks here
// when the DLL is loaded; the program then asks for them (cruisn_recomp_module) and hands over its table of calls back
// into it (cruisn_rc_host.h). Nothing of the program is linked into the DLL: the blocks reach the program's objects
// through the pointers they are given.
#include "cruisn_rc_host.h"
#include "../cpu/tms320c3x/c3x_recomp_registry.h"
#include "../cpu/adsp2100/adsp_recomp_registry.h"
#include "../cpu/mips3/mips3_recomp_registry.h"

#if defined(_WIN32)
#define CRUISN_RC_EXPORT extern "C" __declspec(dllexport)
#else
#define CRUISN_RC_EXPORT extern "C" __attribute__((visibility("default")))
#endif

const CruisnRcHost *cruisn_rc_host = nullptr;
const Mips3RcHost *mips3_rc_host = nullptr;   // (the MIPS blocks' calls into the program: set when the program attaches them)

namespace {
C3xRecompSet *g_c3x = nullptr;
AdspRecompSet *g_adsp = nullptr;
Mips3RecompSet *g_mips3 = nullptr;
}

void c3x_recomp_register(C3xRecompSet *set) { set->next = g_c3x; g_c3x = set; }
const C3xRecompSet *c3x_recomp_sets() { return g_c3x; }
void adsp_recomp_register(AdspRecompSet *set) { set->next = g_adsp; g_adsp = set; }
const AdspRecompSet *adsp_recomp_sets() { return g_adsp; }
void mips3_recomp_register(Mips3RecompSet *set) { set->next = g_mips3; g_mips3 = set; }
const Mips3RecompSet *mips3_recomp_sets() { return g_mips3; }

// abi: the program's CRUISN_RC_MODULE_ABI; a module made for another one is not used
CRUISN_RC_EXPORT int cruisn_recomp_module(unsigned abi, const CruisnRcHost *host, C3xRecompSet **c3x, AdspRecompSet **adsp)
{
	if (abi != CRUISN_RC_MODULE_ABI) return 0;
	cruisn_rc_host = host;
	*c3x = g_c3x;
	*adsp = g_adsp;
	return 1;
}

// The MIPS blocks (California Speed, the Seattle board), asked for apart: abi is the program's MIPS3_RC_ABI. The program
// hands over its table of calls when it attaches a set to its CPU (Mips3RecompSet::host).
CRUISN_RC_EXPORT int cruisn_recomp_mips3(unsigned abi, Mips3RecompSet **mips3)
{
	if (abi != MIPS3_RC_ABI) return 0;
	*mips3 = g_mips3;
	return 1;
}
