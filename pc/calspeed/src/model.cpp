#include "model.h"

#include <cstring>

namespace cs {
namespace {
struct Reader
{
	const Bytes &b;
	size_t p = 0;
	bool ok = true;
	const uint8_t *take(size_t n) { static const uint8_t zero[256] = {}; if (p + n > b.size()) { ok = false; return zero; } p += n; return &b[p - n]; }
	uint32_t u() { return rd32(take(4)); }
	int i() { return int(u()); }
	float f() { return rdf(take(4)); }
	Vec3 v() { const float x = f(), y = f(), z = f(); return {x, y, z}; }
	std::string s(size_t n) { const char *c = reinterpret_cast<const char *>(take(n)); return lower(std::string(c, strnlen(c, n))); }
};
void split(const std::string &file, Model &m)
{
	const size_t slash = file.rfind('/'), dot = file.rfind('.');
	m.folder = slash == std::string::npos ? "" : lower(file.substr(0, slash));
	m.name = lower(file.substr(slash == std::string::npos ? 0 : slash + 1, dot == std::string::npos ? std::string::npos : dot - (slash == std::string::npos ? 0 : slash + 1)));
}
void anim_from(const uint8_t *p, Anim &a)
{
	for (int i = 0; i < 10; i++) { a.raw_i[i] = int32_t(rd32(p + 4 * i)); a.raw[i] = rdf(p + 4 * i); }
	a.flags = uint32_t(a.raw_i[0]);
	a.du = a.raw[1];
	a.dv = a.raw[2];
	if (!(a.flags & 0x30)) a.raw_i[7] = a.flags & 4 ? a.raw_i[8] - 1 : 0;
}
}

// LoadIncP1
bool load_p1(const Disk &d, const std::string &file, Model &m, std::string &err)
{
	Bytes b;
	if (!d.read(file, b)) { err = "no file " + file; return false; }
	Reader r{b};
	m = Model{};
	split(file, m);
	if (std::memcmp(r.take(4), ".P1 ", 4)) { err = file + ": not a .p1 file"; return false; }
	const int version = r.i();
	m.flags = r.u();
	const int index = r.i();
	const bool old = index > 0;
	const int points = old ? index : r.i();
	const int faces = r.i();
	r.u();                                                     // (faces and the places in their lists)
	const int textures = r.i();
	m.centre = r.v();
	m.radius = r.f();
	if (points < 0 || points > 20000 || faces < 0 || faces > 20000 || textures < 0 || textures > 200) { err = file + ": sizes"; return false; }
	for (int i = 0; i < textures; i++) m.textures.push_back(r.s(8));
	m.points.resize(size_t(points));
	for (auto &p : m.points) { p.pos = r.v(); p.normal = r.v(); }
	for (int i = 0; i < faces && r.ok; i++)
	{
		Face f;
		if (!old) f.first_group = r.i();
		f.corners = r.i();
		const uint32_t t = r.u();
		if (textures && int32_t(t) >= 0 && int(t & 0xffff) < textures) { f.texture = int(t & 0xffff); f.palette = int(t >> 16); }
		f.flags = r.u();
		if (version >= 5 && (f.flags & 0x4000000)) { Anim a; anim_from(r.take(40), a); f.anim = int(m.anims.size()); m.anims.push_back(a); }
		f.normal = r.v();
		if (f.corners < 0 || f.corners > 4) { err = file + ": a face's corners"; return false; }
		for (int k = 0; k < f.corners; k++) { f.c[k].point = r.i(); f.c[k].u = r.f(); f.c[k].v = r.f(); }
		m.faces.push_back(f);
	}
	if (!r.ok) { err = file + ": too short"; return false; }
	m.blended.assign(m.faces.size(), 1);
	return true;
}

// a sector's file is the object as it stands in memory from +8 on, its pointers relative to the object's start (ObjFixup)
bool load_s1b(const Disk &d, const std::string &file, Model &m, std::string &err)
{
	m = Model{};
	split(file, m);
	if (!d.read(file, m.image)) { err = "no file " + file; return false; }
	m.sector = true;
	const size_t size = m.image.size() + 8;
	auto at = [&](uint32_t off, size_t n) -> const uint8_t * { return off >= 8 && off + n <= size ? &m.image[off - 8] : nullptr; };
	if (!at(8, 0xcc)) { err = file + ": too short"; return false; }
	m.flags = m.word(0x18);
	m.centre = {m.real(0x1c), m.real(0x20), m.real(0x24)};
	m.radius = m.real(0x34);
	m.p_first = int(m.word(0xa8));
	m.p_last = int(m.word(0xac));
	m.end_turn = m.real(0xb8);
	const uint32_t faces = m.word(0x6c), points = m.word(0x70), textures = m.word(0x74), groups = m.word(0x7c);
	const uint8_t *pt = at(m.word(0x88), size_t(points) * 24), *fc = at(m.word(0x84), size_t(faces) * 0x58), *gr = at(m.word(0x80), size_t(groups) * 12);
	if (points > 5000 || faces > 2000 || textures > 100 || groups > 20 || !pt || !fc || !gr) { err = file + ": sizes"; return false; }
	const uint8_t *names = at(uint32_t(size - textures * 16), textures * 16);
	for (uint32_t i = 0; i < textures && names; i++) { const char *c = reinterpret_cast<const char *>(names + 16 * i); m.textures.push_back(lower(std::string(c, strnlen(c, 16)))); }
	m.points.resize(points);
	for (uint32_t i = 0; i < points; i++, pt += 24) m.points[i] = {{rdf(pt), rdf(pt + 4), rdf(pt + 8)}, {rdf(pt + 12), rdf(pt + 16), rdf(pt + 20)}};
	for (uint32_t i = 0; i < faces; i++, fc += 0x58)
	{
		Face f;
		f.normal = {rdf(fc), rdf(fc + 4), rdf(fc + 8)};
		const uint32_t t = rd32(fc + 0xc);
		if (int32_t(t) >= 0 && (t & 0xffff) < textures) { f.texture = int(t & 0xffff); f.palette = int(t >> 16); }
		f.corners = int(rd32(fc + 0x14));
		f.flags = rd32(fc + 0x18);
		f.first_group = int(rd32(fc + 0x1c));
		f.extra = rd32(fc + 0x20);
		const bool sprite = f.flags & kFaceSprite;
		if (sprite) { f.height = rdf(fc + 0x30); f.size = rdf(fc + 0x3c); f.turn = rdf(fc + 0x48); }
		if (f.corners < 0 || f.corners > 4) { err = file + ": a face's corners"; return false; }
		for (int k = 0; k < f.corners; k++)
		{
			f.c[k] = {int(rd32(fc + 0x24 + (sprite ? 0 : 12 * k))), rdf(fc + 0x28 + 12 * k), rdf(fc + 0x2c + 12 * k)};
			if (uint32_t(f.c[k].point) >= points) { err = file + ": a face's point"; return false; }
		}
		if (const uint32_t an = rd32(fc + 0x54)) if (const uint8_t *q = at(an, 40)) { Anim a; anim_from(q, a); f.anim = int(m.anims.size()); m.anims.push_back(a); }
		m.faces.push_back(f);
	}
	m.blended.assign(faces, 0);
	std::vector<uint8_t> listed(faces, 0);
	for (uint32_t g = 0; g < groups; g++, gr += 12)
	{
		const uint32_t n = rd32(gr);
		const uint8_t *list = at(rd32(gr + 8), size_t(n) * 4);
		for (uint32_t k = 0; k < n && list; k++)
		{
			const uint32_t i = (rd32(list + 4 * k) - m.word(0x84)) / 0x58;
			if (i >= faces) continue;
			listed[i] = 1;
			if (g == 0 || g == groups - 1) m.blended[i] = 1;
		}
	}
	for (uint32_t i = 0; i < faces; i++) if (!listed[i]) m.faces[i].flags |= kFaceHidden;   // (no list: the game never draws it)
	return true;
}

// LoadWorld
bool load_world(const Disk &d, const std::string &folder, World &w, std::string &err)
{
	Bytes b;
	if (!d.read(folder + "/test.w1", b)) { err = "no track " + folder; return false; }
	Reader r{b};
	w = World{};
	w.folder = folder;
	if (std::memcmp(r.take(4), ".W1 ", 4)) { err = folder + ": not a .w1 file"; return false; }
	if (const int v = r.i(); v < 5 || v > 7) { err = folder + ": version"; return false; }
	w.light = r.v();
	r.f();
	w.ambient = r.f();
	w.mountain_ambient = r.f();
	w.laps = r.i();
	const int n = r.i();
	for (int i = 0; i < n && r.ok && i < 256; i++)
	{
		WorldSector s;
		s.name = r.s(8);
		s.flags = r.u();
		s.pos = r.v();
		s.heading = r.f();
		s.length = r.f();
		std::memcpy(s.fog, r.take(64), 64);
		s.fog_rate = r.f();
		s.fog_colour = r.u();
		for (uint32_t &t : s.tail) t = r.u();
		w.sectors.push_back(std::move(s));
	}
	if (!r.ok || w.sectors.empty()) { err = folder + ": too short"; return false; }
	return true;
}

}   // namespace cs
