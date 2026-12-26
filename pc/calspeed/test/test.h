#pragma once
#include "../src/game/lib.h"
#include <initializer_list>
#include <string>
#include <vector>
namespace game {
struct Note { const char *name; std::vector<uint32_t> v; bool operator==(const Note &o) const { return !std::strcmp(name, o.name) && v == o.v; } };
extern std::vector<Note> *g_notes;
template <class... T> void note(const char *n, T... a) { if (g_notes) g_notes->push_back({n, { a.u()... }}); }
inline void note_corners(const char *n, std::initializer_list<W> c)
{
	if (!g_notes) return;
	Note k{n, {}}; for (W w : c) for (int i = 0; i < 12; i++) k.v.push_back(w.p<uint32_t>()[i]);
	g_notes->push_back(k);
}
}
