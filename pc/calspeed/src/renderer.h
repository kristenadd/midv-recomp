// Draws the game's models with OpenGL. A model's still faces lie in a vertex buffer, lit by the vertex shader as the original lit
// them; faces with moving textures, the blended ones (sorted by depth, as the original's DrawAlphaFaces) and all the game makes up
// itself (shadows, sparks, the HUD) go through one stream of vertices a frame.
#pragma once
#include "gl.h"
#include "model.h"
#include "texture.h"

#include <memory>
#include <unordered_map>

namespace cs {

struct Texture
{
	std::string name;
	GLuint id = 0;
	int w = 256, h = 256;
	float su = 1.0f / 256, sv = 1.0f / 256;        // the game's units (256: the longer side) to 0..1
	bool blended = false;
	int refs = 0;
};
class Textures
{
public:
	explicit Textures(const Disk &d) : m_disk(d) {}
	Texture *get(const std::string &folder, const std::string &name, int palette = 0);   // <folder>/3df, then 3df, then newcars/3df
	void release(Texture *t);
	void collect();                                                                       // frees what nobody holds
private:
	const Disk &m_disk;
	std::unordered_map<std::string, std::unique_ptr<Texture>> m_all;
};

struct Vertex                                      // in both the models' buffers and the stream
{
	float x, y, z;
	int16_t n[3], shade;                           // the normal * 32767; shade: -1 lit, 0..255 * 64 the shade itself
	float u, v;
	float dx, dy;                                  // a sprite's corner: across the view, up
};
struct GpuModel
{
	struct Batch { Texture *tex; bool water; int first, count; };
	struct Loose { int face; Texture *tex; bool blended; };       // drawn through the stream
	std::shared_ptr<const Model> model;
	GLuint vao = 0, vbo = 0, ibo = 0;
	std::vector<Batch> batches;
	std::vector<Loose> loose;
	std::vector<Texture *> held;
	std::vector<Anim> anims;                       // where the moving textures are
	std::vector<Corner> anim_uv;                   // ... and those faces' corners now, 4 each
	std::vector<uint8_t> anim_hidden;
};

struct Camera
{
	Mat3 view;                                     // view = view * (world + move)
	Vec3 move;
	float slope_x = 1, slope_y = 0.75f;            // tangents of half the angles
	float yaw = 0;                                 // sprites turn to it
};
struct Placing
{
	Vec3 pos;
	Mat3 turn;
	float heading = 0;
	float shade = 255;                             // the brightest (a car's is the road's under it)
	int palette = 0;
	bool sector = false;                           // water does not write depth
	float ambient = -1;                            // < 0: the world's
};

class Renderer
{
public:
	bool init(std::string &err);
	std::unique_ptr<GpuModel> upload(std::shared_ptr<const Model> m, Textures &t, int palette = 0);
	void destroy(GpuModel &m, Textures &t);

	void begin(int w, int h, uint32_t clear);      // a frame into the bound framebuffer, w x h
	void set_camera(const Camera &c);
	void set_light(const Vec3 &dir, float ambient) { m_light = dir; m_ambient = ambient; }
	void set_fog(const uint8_t table[64], uint32_t rgb);
	void draw(GpuModel &m, const Placing &p);      // blended faces are kept until flush_blended
	void flush_blended();
	void animate(GpuModel &m, float fps);

	// free quads and triangles in the world (4 corners), blended or not, drawn at once in order
	struct Corner3 { Vec3 p; float u, v; float shade; float alpha; };
	enum : uint32_t { kBlend = 1, kNoDepthTest = 2, kNoDepthWrite = 4, kAdd = 8, kFog = 16, kDouble = 32 };
	void quad(const Corner3 c[4], Texture *t, uint32_t how);
	// the picture's own coordinates (512 x 384, y down)
	struct Corner2 { float x, y, u, v; uint32_t rgba; };
	void quad2d(const Corner2 c[4], Texture *t, uint32_t how = kBlend);
	void flush();                                  // the stream so far
	int triangles = 0, draws = 0;

private:
	struct SVertex { float x, y, z, u, v; uint8_t c[4]; };
	struct Blended { float key; Texture *tex; int first, count; };
	struct Run { Texture *tex; uint32_t how; bool flat; int first, count; };
	void push(const SVertex *v, int n, Texture *t, uint32_t how, bool flat);
	void stream_draw(const std::vector<SVertex> &v, const std::vector<Run> &runs);
	void state(uint32_t how);
	bool visible(const Model &m, const Placing &p) const;
	GLuint m_prog = 0, m_sprog = 0, m_svao = 0, m_svbo = 0, m_fogtex = 0, m_white = 0;
	size_t m_scap = 0;
	int m_w = 0, m_h = 0;
	Camera m_cam;
	float m_vp[16] = {};
	Vec3 m_light;
	float m_ambient = 0;
	uint8_t m_fog[64] = {};
	uint32_t m_fogrgb = 0;
	std::vector<SVertex> m_stream, m_bverts;
	std::vector<Run> m_runs;
	std::vector<Blended> m_blended;
	struct { GLint vp, turn, pos, light, amb, scale, axis, sprite, fog; } m_u{};
	struct { GLint vp, fog, tex; } m_su{};
};

}   // namespace cs
