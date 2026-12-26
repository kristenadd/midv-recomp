// check <disk>: loads every track, model and texture the disk has and says what does not load.
#include "model.h"
#include "texture.h"
#include <cstdio>
using namespace cs;
int main(int c, char **v)
{
	Disk d; std::string err;
	if (c < 2 || !d.open(v[1], err)) { std::printf("%s\n", err.c_str()); return 1; }
	const char *tracks[] = {"silicon", "scruz", "monterey", "laguna", "hwy1", "centval", "la", "willow", "sd", "mojave", "yosemite", "shasta", "sears", "sf"};
	int bad = 0, sectors = 0, textures = 0; size_t faces = 0;
	for (const char *t : tracks)
	{
		World w;
		if (!load_world(d, t, w, err)) { std::printf("%s\n", err.c_str()); bad++; continue; }
		float len = 0; std::string line; size_t blended = 0;
		for (auto &s : w.sectors)
		{
			Model m; len += s.length;
			if (!load_s1b(d, std::string(t) + "/" + s.name + ".s1b", m, err)) { std::printf("%s\n", err.c_str()); bad++; continue; }
			sectors++; faces += m.faces.size();
			for (auto x : m.blended) blended += x;
			for (auto &n : m.textures) { Bytes b; Image i; textures++; if (!d.read(std::string(t) + "/3df/" + n + ".fxb", b)) { std::printf("%s: no texture %s\n", m.name.c_str(), n.c_str()); bad++; } else if (!decode_fxb(b, i)) { std::printf("%s: texture %s not decoded\n", t, n.c_str()); bad++; } }
		}
		std::printf("%-9s %2zu sectors, laps %d, length %.0f, light %.2f %.2f %.2f, ambient %.2f, faces in blended lists %zu\n", t, w.sectors.size(), w.laps, len, w.light.x, w.light.y, w.light.z, w.ambient, blended);
	}
	std::printf("%d sectors, %zu faces, %d textures, %d problems\n", sectors, faces, textures, bad);
}
