#include "recomp_module.h"

#include "compat/cruisn_rc_host.h"
#include "cpu/adsp2100/adsp2100.h"
#include "cpu/mips3/mips3_recomp_registry.h"
#include "cpu/tms320c3x/tms320c3x.h"

#include <vector>
#include "platform/os.h"

// the MIPS sets the program knows (mips3_recomp_registry.h): a module's, registered when it is loaded; the game program
// attaches them to its CPU (mips3_recomp_attach, which also checks the set's layout)
namespace {
Mips3RecompSet *g_mips3 = nullptr;
}
void mips3_recomp_register(Mips3RecompSet *set) { set->next = g_mips3; g_mips3 = set; }
const Mips3RecompSet *mips3_recomp_sets() { return g_mips3; }

bool recomp_load_module(const std::string &dll, std::string &err)
{
	void *h = os::lib_open(dll, err);
	return h && recomp_use_module(h, dll, err);
}

bool recomp_use_module(void *h, const std::string &dll, std::string &err)
{
	using Entry = int (*)(unsigned, const CruisnRcHost *, C3xRecompSet **, AdspRecompSet **);
	auto entry = reinterpret_cast<Entry>(os::lib_symbol(h, "cruisn_recomp_module"));
	C3xRecompSet *c3x = nullptr;
	AdspRecompSet *adsp = nullptr;
	if (!entry || !entry(CRUISN_RC_MODULE_ABI, cruisn_rc_host_table(), &c3x, &adsp))
	{
		os::lib_close(h);
		err = dll + " is not a recompiled module of this program";
		return false;
	}
	// (the module's lists are rebuilt as the program's: registering a set changes its link)
	std::vector<C3xRecompSet *> cs;
	for (C3xRecompSet *s = c3x; s; s = s->next) cs.push_back(s);
	std::vector<AdspRecompSet *> as;
	for (AdspRecompSet *s = adsp; s; s = s->next) as.push_back(s);
	// (a module made by another build of the program: its blocks would reach for members where this build does not have them)
	for (C3xRecompSet *s : cs) if (s->layout != tms320c3x_device::recomp_layout()) { err = dll + " was made for another build of this program"; return false; }
	for (AdspRecompSet *s : as) if (s->layout != adsp21xx_device::recomp_layout()) { err = dll + " was made for another build of this program"; return false; }
	// (a module with MIPS blocks: California Speed; their layout is checked when they are attached to a CPU)
	std::vector<Mips3RecompSet *> ms;
	using MipsEntry = int (*)(unsigned, Mips3RecompSet **);
	if (auto mips_entry = reinterpret_cast<MipsEntry>(os::lib_symbol(h, "cruisn_recomp_mips3")))
	{
		Mips3RecompSet *first = nullptr;
		if (!mips_entry(MIPS3_RC_ABI, &first)) { err = dll + " was made for another build of this program"; return false; }
		for (Mips3RecompSet *s = first; s; s = s->next) ms.push_back(s);
	}
	for (C3xRecompSet *s : cs) c3x_recomp_register(s);
	for (AdspRecompSet *s : as) adsp_recomp_register(s);
	for (Mips3RecompSet *s : ms) mips3_recomp_register(s);
	return true;   // (the DLL stays loaded for the rest of the program's life)
}
