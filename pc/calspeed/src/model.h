// The game's objects: .p1 files (a car's body, a tyre, the mountains) and .s1b files (a track's sector with its road, the ways the
// cars take and what stands beside it).
#pragma once
#include "disk.h"
#include "mathx.h"

namespace cs {

struct Point { Vec3 pos, normal; };
struct Corner { int point; float u, v; };          // u, v: 256 the longer side of the texture
struct Anim                                        // a face's moving texture (Animate)
{
	uint32_t flags = 0;                            // 1 stopped, 2 once, 4 backwards, 8 to and fro, 10 / 20 slides in u / v, 40 / 80 blinks
	float du = 0, dv = 0;                          // a picture's size in the texture, or the slide's step
	float raw[10] = {};
	int32_t raw_i[10] = {};
};
struct Face
{
	Vec3 normal;
	int texture = -1;                              // in Model::textures
	int palette = 0;
	uint32_t flags = 0;
	int corners = 0;
	int first_group = -1;
	uint32_t extra = 0;                            // (+20)
	float height = 0, size = 0, turn = 0;          // a sprite (one point, its foot): height (+30), half width (+3C), turn (+48)
	Corner c[4] = {};
	int anim = -1;
};
enum : uint32_t { kFaceHidden = 0x200, kFaceSprite = 0x2000000, kFaceTwoSided = 0x8000000, kFaceShade = 0x700000 };

struct Model
{
	std::string name, folder;
	uint32_t flags = 0;
	Vec3 centre;
	float radius = 0;
	std::vector<std::string> textures;
	std::vector<Point> points;
	std::vector<Face> faces;
	std::vector<Anim> anims;
	std::vector<uint8_t> blended;                  // a face: in the first or the last list, those are drawn blended when their texture is
	// a sector's
	bool sector = false;
	int p_first = 0, p_last = 0;                   // the points where the road comes in and goes out
	float end_turn = 0;                            // the heading at the end against the start's
	Bytes image;                                   // the file as it is, offsets from its start - 8 (road, ways, objects: road.cpp)
	uint32_t word(uint32_t off) const { return off >= 8 && off - 4 <= image.size() ? rd32(&image[off - 8]) : 0; }
	float real(uint32_t off) const { return off >= 8 && off - 4 <= image.size() ? rdf(&image[off - 8]) : 0; }
};
bool load_p1(const Disk &d, const std::string &file, Model &m, std::string &err);
bool load_s1b(const Disk &d, const std::string &file, Model &m, std::string &err);

struct WorldSector                                 // a line of the track's .w1
{
	std::string name;
	uint32_t flags = 0;                            // 1 a checkpoint at its start, 2 the finish
	Vec3 pos;
	float heading = 0, length = 0;
	uint8_t fog[64] = {};
	float fog_rate = 0;
	uint32_t fog_colour = 0;
	uint32_t tail[8] = {};                         // (1, near, far, density, ?, ?, two speeds: 60, 60)
};
struct World
{
	std::string folder;
	Vec3 light;
	float ambient = 0, mountain_ambient = 1;
	int laps = 1;
	std::vector<WorldSector> sectors;
};
bool load_world(const Disk &d, const std::string &folder, World &w, std::string &err);

}   // namespace cs
