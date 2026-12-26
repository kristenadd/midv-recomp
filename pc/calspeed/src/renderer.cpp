#include "renderer.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace cs {
namespace {

// The fog: the chip's table of 64 by the distance w, four entries an octave, straight between them (in 1/w).
#define FOG_GLSL \
	"uniform sampler2D u_fogtab; uniform vec3 u_fog;\n" \
	"vec3 fogged(vec3 c) {\n" \
	"  float iw = clamp(gl_FragCoord.w, 1.6e-5, 0.99999);\n" \
	"  float e = floor(-log2(iw)); float m = iw * exp2(e + 1.0);\n" \
	"  float t = 4.0 * (e + 2.0 - m);\n" \
	"  return mix(c, u_fog, texture(u_fogtab, vec2((t + 0.5) / 64.0, 0.5)).r);\n}\n"

const char *kVs = CS_GLSL
	"layout(location=0) in vec3 a_pos; layout(location=1) in vec4 a_nrm; layout(location=2) in vec2 a_uv; layout(location=3) in vec2 a_spr;\n"
	"uniform mat4 u_vp; uniform mat3 u_turn; uniform vec3 u_pos; uniform vec3 u_light; uniform float u_amb; uniform float u_scale;\n"
	"uniform vec3 u_axis; uniform float u_sprite;\n"
	"out vec2 v_uv; out float v_shade;\n"
	"void main() {\n"
	"  vec3 p = u_turn * a_pos;\n"
	"  float l = max(dot(u_turn * a_nrm.xyz, u_light) , 0.0);\n"
	"  if (a_spr != vec2(0.0)) { p += u_axis * a_spr.x + vec3(0.0, a_spr.y, 0.0); l = u_sprite; }\n"
	"  v_shade = a_nrm.w < 0.0 ? min(l + u_amb, 1.0) * u_scale : a_nrm.w * (32767.0 / 64.0 / 255.0);\n"
	"  v_uv = a_uv; gl_Position = u_vp * vec4(p + u_pos, 1.0);\n}\n";
const char *kFs = CS_GLSL
	"in vec2 v_uv; in float v_shade; uniform sampler2D u_tex; out vec4 o;\n" FOG_GLSL
	"void main() { vec4 t = texture(u_tex, v_uv); if (t.a < 0.02) discard; o = vec4(fogged(t.rgb * v_shade), 1.0); }\n";
const char *kSvs = CS_GLSL
	"layout(location=0) in vec3 a_pos; layout(location=1) in vec2 a_uv; layout(location=2) in vec4 a_col;\n"
	"uniform mat4 u_vp; out vec2 v_uv; out vec4 v_col;\n"
	"void main() { v_uv = a_uv; v_col = a_col; gl_Position = u_vp * vec4(a_pos, 1.0); }\n";
const char *kSfs = CS_GLSL
	"in vec2 v_uv; in vec4 v_col; uniform sampler2D u_tex; uniform float u_dofog; out vec4 o;\n" FOG_GLSL
	"void main() { vec4 t = texture(u_tex, v_uv) * v_col; if (t.a < 0.02) discard; o = vec4(u_dofog > 0.5 ? fogged(t.rgb) : t.rgb, t.a); }\n";

GLuint compile(GLenum type, const char *src, std::string &err)
{
	const GLuint s = glCreateShader(type);
	glShaderSource(s, 1, &src, nullptr);
	glCompileShader(s);
	GLint ok = 0;
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) { char log[2048]; glGetShaderInfoLog(s, sizeof log, nullptr, log); err = log; }
	return s;
}
GLuint link(const char *vs, const char *fs, std::string &err)
{
	const GLuint p = glCreateProgram(), v = compile(GL_VERTEX_SHADER, vs, err), f = compile(GL_FRAGMENT_SHADER, fs, err);
	glAttachShader(p, v);
	glAttachShader(p, f);
	glLinkProgram(p);
	glDeleteShader(v);
	glDeleteShader(f);
	GLint ok = 0;
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok && err.empty()) { char log[2048]; glGetProgramInfoLog(p, sizeof log, nullptr, log); err = log; }
	return p;
}
int16_t s16(float v) { return int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); }
float face_shade(uint32_t flags) { return float(((flags & kFaceShade) >> 20) + 1) * 31.875f; }
// the corners of a sprite before it turns to the view: across, up (PrepSingleFace: the foot's two are 2 and 3)
void sprite_corner(const Face &f, int k, float &dx, float &dy)
{
	dx = k == 1 || k == 2 ? f.size : -f.size;
	dy = k < 2 ? f.height : 0;
	if (f.turn != 0)
	{
		const float my = f.height * 0.5f, s = std::sin(f.turn), c = std::cos(f.turn), y = dy - my, x = dx;
		dx = x * c - y * s;
		dy = x * s + y * c + my;
	}
	if (dx == 0 && dy == 0) dx = 1e-4f;
}

}   // namespace

// ---- textures ----

Texture *Textures::get(const std::string &folder, const std::string &name, int palette)
{
	Bytes b;
	std::string key;
	for (const std::string &dir : {folder + "/3df/", std::string("3df/"), std::string("newcars/3df/")})
	{
		const std::string file = dir + name + ".fxb", k = file + ":" + std::to_string(palette);
		if (const auto it = m_all.find(k); it != m_all.end()) { it->second->refs++; return it->second.get(); }
		if (key.empty() && m_disk.exists(file)) { key = k; m_disk.read(file, b); break; }
	}
	Image im;
	if (key.empty() || !decode_fxb(b, im, palette)) return nullptr;
	auto t = std::make_unique<Texture>();
	t->name = name;
	t->w = im.w;
	t->h = im.h;
	const float longer = float(std::max(im.w, im.h));
	t->su = longer / (256.0f * float(im.w));
	t->sv = longer / (256.0f * float(im.h));
	t->blended = im.blended;
	t->refs = 1;
	glGenTextures(1, &t->id);
	glBindTexture(GL_TEXTURE_2D, t->id);
	int w = im.w, h = im.h;
	for (int l = 0; l < im.levels; l++, w = std::max(1, w / 2), h = std::max(1, h / 2))
		glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, im.level[size_t(l)].data());
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, im.levels - 1);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, im.levels > 1 ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	return (m_all[key] = std::move(t)).get();
}
void Textures::release(Texture *t) { if (t && t->refs > 0) t->refs--; }
void Textures::collect()
{
	for (auto it = m_all.begin(); it != m_all.end();)
		if (!it->second->refs) { glDeleteTextures(1, &it->second->id); it = m_all.erase(it); }
		else ++it;
}

// ---- models ----

bool Renderer::init(std::string &err)
{
	m_prog = link(kVs, kFs, err);
	m_sprog = link(kSvs, kSfs, err);
	if (!err.empty()) return false;
	m_u = {glGetUniformLocation(m_prog, "u_vp"), glGetUniformLocation(m_prog, "u_turn"), glGetUniformLocation(m_prog, "u_pos"), glGetUniformLocation(m_prog, "u_light"),
	       glGetUniformLocation(m_prog, "u_amb"), glGetUniformLocation(m_prog, "u_scale"), glGetUniformLocation(m_prog, "u_axis"), glGetUniformLocation(m_prog, "u_sprite"),
	       glGetUniformLocation(m_prog, "u_fog")};
	m_su = {glGetUniformLocation(m_sprog, "u_vp"), glGetUniformLocation(m_sprog, "u_fog"), glGetUniformLocation(m_sprog, "u_dofog")};
	for (const GLuint p : {m_prog, m_sprog})
	{
		glUseProgram(p);
		glUniform1i(glGetUniformLocation(p, "u_tex"), 0);
		glUniform1i(glGetUniformLocation(p, "u_fogtab"), 1);
	}
	glGenTextures(1, &m_fogtex);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, m_fogtex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 64, 1, 0, GL_RED, GL_UNSIGNED_BYTE, m_fog);
	for (const GLenum p : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, p, GL_LINEAR);
	for (const GLenum p : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, p, GL_CLAMP_TO_EDGE);
	glActiveTexture(GL_TEXTURE0);
	glGenTextures(1, &m_white);
	glBindTexture(GL_TEXTURE_2D, m_white);
	const uint32_t white = 0xffffffffu;
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
	for (const GLenum p : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, p, GL_NEAREST);
	glGenVertexArrays(1, &m_svao);
	glGenBuffers(1, &m_svbo);
	glBindVertexArray(m_svao);
	glBindBuffer(GL_ARRAY_BUFFER, m_svbo);
	const GLsizei st = sizeof(SVertex);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, st, reinterpret_cast<void *>(offsetof(SVertex, x)));
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, st, reinterpret_cast<void *>(offsetof(SVertex, u)));
	glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, st, reinterpret_cast<void *>(offsetof(SVertex, c)));
	for (GLuint i = 0; i < 3; i++) glEnableVertexAttribArray(i);
	glBindVertexArray(0);
	return true;
}

std::unique_ptr<GpuModel> Renderer::upload(std::shared_ptr<const Model> mp, Textures &tx, int palette)
{
	const Model &m = *mp;
	auto g = std::make_unique<GpuModel>();
	g->model = mp;
	g->anims = m.anims;
	g->anim_uv.resize(m.anims.size() * 4);
	g->anim_hidden.assign(m.anims.size(), 0);
	std::unordered_map<int, Texture *> tex;                        // texture | palette << 16
	auto texture = [&](const Face &f) -> Texture * {
		if (f.texture < 0) return nullptr;
		const int pal = std::max(f.palette, palette), k = f.texture | pal << 16;
		if (const auto it = tex.find(k); it != tex.end()) return it->second;
		Texture *t = tx.get(m.folder, m.textures[size_t(f.texture)], pal);
		if (t) g->held.push_back(t);
		return tex[k] = t;
	};
	std::vector<Vertex> verts;
	struct Sub { Texture *t; bool water; std::vector<uint16_t> idx; };
	std::vector<Sub> subs;
	for (size_t i = 0; i < m.faces.size(); i++)
	{
		const Face &f = m.faces[i];
		if ((f.flags & kFaceHidden) || f.corners < 3) continue;
		Texture *t = texture(f);
		if (!t) continue;
		if (f.anim >= 0) for (int k = 0; k < 4; k++) g->anim_uv[size_t(f.anim) * 4 + size_t(k)] = f.c[k];
		const bool blended = m.blended[i] && t->blended;
		if (blended || f.anim >= 0) { g->loose.push_back({int(i), t, blended}); continue; }
		const bool water = m.sector && !t->name.compare(0, 5, "water");
		Sub *s = nullptr;
		for (Sub &x : subs) if (x.t == t && x.water == water) s = &x;
		if (!s) { subs.push_back({t, water, {}}); s = &subs.back(); }
		const bool sprite = f.flags & kFaceSprite;
		// the corners the right way round for the face's normal, a second time from behind when it has two sides
		bool turned = false;
		if (!sprite)
		{
			const Vec3 &a = m.points[size_t(f.c[0].point)].pos, &b = m.points[size_t(f.c[1].point)].pos, &c = m.points[size_t(f.c[2].point)].pos;
			Vec3 n = cross(b - a, c - a);
			if (f.corners == 4) n += cross(c - a, m.points[size_t(f.c[3].point)].pos - a);
			turned = dot(n, f.normal) < 0;
		}
		const int sides = !sprite && (f.flags & kFaceTwoSided) ? 2 : 1;
		for (int side = 0; side < sides; side++)
		{
			const uint16_t base = uint16_t(verts.size());
			for (int k = 0; k < f.corners; k++)
			{
				const Point &p = m.points[size_t(f.c[k].point)];
				const Vec3 n = side ? -p.normal : p.normal;
				Vertex v{p.pos.x, p.pos.y, p.pos.z, {s16(n.x), s16(n.y), s16(n.z)}, int16_t(-32767), f.c[k].u * t->su, f.c[k].v * t->sv, 0, 0};
				if (f.flags & kFaceShade) v.shade = int16_t(face_shade(f.flags) * 64.0f);
				if (sprite) sprite_corner(f, k, v.dx, v.dy);
				verts.push_back(v);
			}
			const bool flip = turned != (side == 1);
			for (int k = 2; k < f.corners; k++)
				for (const int j : {0, flip ? k : k - 1, flip ? k - 1 : k}) s->idx.push_back(uint16_t(base + j));
			if (sprite) for (int k = 2; k < f.corners; k++) for (const int j : {0, k, k - 1}) s->idx.push_back(uint16_t(base + j));
		}
	}
	std::vector<uint16_t> idx;
	for (const bool water : {false, true})
		for (const Sub &s : subs)
			if (s.water == water)
			{
				g->batches.push_back({s.t, s.water, int(idx.size()), int(s.idx.size())});
				idx.insert(idx.end(), s.idx.begin(), s.idx.end());
			}
	if (verts.size() > 65535) std::printf("%s: too many corners\n", m.name.c_str());
	glGenVertexArrays(1, &g->vao);
	glGenBuffers(1, &g->vbo);
	glGenBuffers(1, &g->ibo);
	glBindVertexArray(g->vao);
	glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
	glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(verts.size() * sizeof(Vertex)), verts.data(), GL_STATIC_DRAW);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->ibo);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(idx.size() * 2), idx.data(), GL_STATIC_DRAW);
	const GLsizei st = sizeof(Vertex);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, st, reinterpret_cast<void *>(offsetof(Vertex, x)));
	glVertexAttribPointer(1, 4, GL_SHORT, GL_TRUE, st, reinterpret_cast<void *>(offsetof(Vertex, n)));
	glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, st, reinterpret_cast<void *>(offsetof(Vertex, u)));
	glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, st, reinterpret_cast<void *>(offsetof(Vertex, dx)));
	for (GLuint i = 0; i < 4; i++) glEnableVertexAttribArray(i);
	glBindVertexArray(0);
	return g;
}

void Renderer::destroy(GpuModel &g, Textures &tx)
{
	glDeleteVertexArrays(1, &g.vao);
	glDeleteBuffers(1, &g.vbo);
	glDeleteBuffers(1, &g.ibo);
	for (Texture *t : g.held) tx.release(t);
	g.held.clear();
}

// ---- a frame ----

void Renderer::begin(int w, int h, uint32_t clear)
{
	m_w = w;
	m_h = h;
	triangles = draws = 0;
	m_stream.clear();
	m_runs.clear();
	m_blended.clear();
	m_bverts.clear();
	glViewport(0, 0, w, h);
	glDisable(GL_SCISSOR_TEST);
	glDepthMask(GL_TRUE);
	glClearColor(float(clear >> 16 & 255) / 255, float(clear >> 8 & 255) / 255, float(clear & 255) / 255, 1);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LESS);
	glFrontFace(GL_CCW);
	glCullFace(GL_BACK);
}

void Renderer::set_camera(const Camera &c)
{
	m_cam = c;
	// clip = (x / slope, y / slope, z, -z of the view)
	const float n = 1.0f, f = 200000.0f, a = (f + n) / (n - f), b = 2 * f * n / (n - f);
	const float *v = c.view.m;
	for (int k = 0; k < 3; k++)
	{
		m_vp[4 * k] = v[k] / c.slope_x;
		m_vp[4 * k + 1] = v[3 + k] / c.slope_y;
		m_vp[4 * k + 2] = v[6 + k] * a;
		m_vp[4 * k + 3] = -v[6 + k];
	}
	m_vp[12] = m_vp[13] = m_vp[15] = 0;
	m_vp[14] = b;
}

void Renderer::set_fog(const uint8_t t[64], uint32_t rgb)
{
	m_fogrgb = rgb;
	if (!std::memcmp(t, m_fog, 64)) return;
	std::memcpy(m_fog, t, 64);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, m_fogtex);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 1, GL_RED, GL_UNSIGNED_BYTE, m_fog);
	glActiveTexture(GL_TEXTURE0);
}

bool Renderer::visible(const Model &m, const Placing &p) const   // clipObj: the object's place and radius against the view
{
	const Vec3 v = m_cam.view * (p.pos + m_cam.move);
	const float r = m.radius;
	if (v.z > r) return false;
	const float kx = std::sqrt(1 + m_cam.slope_x * m_cam.slope_x), ky = std::sqrt(1 + m_cam.slope_y * m_cam.slope_y);
	return std::fabs(v.x) + v.z * m_cam.slope_x < r * kx && std::fabs(v.y) + v.z * m_cam.slope_y < r * ky;
}

void Renderer::draw(GpuModel &g, const Placing &p)
{
	const Model &m = *g.model;
	if (!visible(m, p)) return;
	const Vec3 at = p.pos + m_cam.move;
	const float amb = p.ambient < 0 ? m_ambient : p.ambient;
	const Vec3 axis = rot_y(m_cam.yaw) * Vec3{1, 0, 0};
	const float sprite = std::max(0.0f, dot(m_cam.view.row(2), m_light));
	if (!g.batches.empty())
	{
		glUseProgram(m_prog);
		glUniformMatrix4fv(m_u.vp, 1, GL_FALSE, m_vp);
		glUniformMatrix3fv(m_u.turn, 1, GL_TRUE, p.turn.m);
		glUniform3f(m_u.pos, at.x, at.y, at.z);
		glUniform3f(m_u.light, m_light.x, m_light.y, m_light.z);
		glUniform1f(m_u.amb, amb);
		glUniform1f(m_u.scale, p.shade / 255.0f);
		glUniform3f(m_u.axis, axis.x, axis.y, axis.z);
		glUniform1f(m_u.sprite, sprite);
		glUniform3f(m_u.fog, float(m_fogrgb >> 16 & 255) / 255, float(m_fogrgb >> 8 & 255) / 255, float(m_fogrgb & 255) / 255);
		glEnable(GL_CULL_FACE);
		glEnable(GL_DEPTH_TEST);
		glDepthFunc(GL_LESS);
		glDepthMask(GL_TRUE);
		glDisable(GL_BLEND);
		glBindVertexArray(g.vao);
		for (const auto &b : g.batches)
		{
			if (b.water && p.sector) glDepthMask(GL_FALSE);
			glBindTexture(GL_TEXTURE_2D, b.tex->id);
			glDrawElements(GL_TRIANGLES, b.count, GL_UNSIGNED_SHORT, reinterpret_cast<void *>(size_t(b.first) * 2));
			triangles += b.count / 3;
			draws++;
		}
		glDepthMask(GL_TRUE);
	}
	// the others, worked out here
	const Vec3 eye = p.turn.transposed() * -at;                     // the camera against the object
	const Vec3 light = p.turn.transposed() * m_light, zrow = m_cam.view.row(2);
	std::vector<SVertex> &out = m_bverts;
	SVertex quad[4];
	for (const auto &l : g.loose)
	{
		const Face &f = m.faces[size_t(l.face)];
		if (f.anim >= 0 && g.anim_hidden[size_t(f.anim)]) continue;
		const bool sprite_face = f.flags & kFaceSprite;
		const float side = sprite_face ? 1.0f : dot(f.normal, eye - m.points[size_t(f.c[0].point)].pos);
		if (side <= 0 && !(f.flags & kFaceTwoSided)) continue;
		float nearest = 0;
		for (int k = 0; k < f.corners; k++)
		{
			const Point &pt = m.points[size_t(f.c[k].point)];
			Vec3 w = p.turn * pt.pos;
			float lit = dot(pt.normal, light);
			if (side < 0) lit = -lit;
			if (sprite_face) { float dx, dy; sprite_corner(f, k, dx, dy); w += axis * dx; w.y += dy; lit = sprite; }
			float shade = std::min(std::max(lit, 0.0f) + amb, 1.0f) * p.shade;
			if (f.flags & kFaceShade) shade = face_shade(f.flags);
			w += at;
			const float d = -dot(zrow, w);
			nearest = std::max(nearest, d > 1e-6f ? 1 / d : 0.0f);
			const Corner &c = f.anim >= 0 ? g.anim_uv[size_t(f.anim) * 4 + size_t(k)] : f.c[k];
			const uint8_t s = uint8_t(std::clamp(shade, 0.0f, 255.0f));
			quad[k] = {w.x, w.y, w.z, c.u * l.tex->su, c.v * l.tex->sv, {s, s, s, 255}};
		}
		if (l.blended)
		{
			if (nearest <= 0) continue;                             // (all of it behind the camera)
			m_blended.push_back({nearest, l.tex, int(out.size()), f.corners});
			out.insert(out.end(), quad, quad + f.corners);
		}
		else push(quad, f.corners, l.tex, kFog, false);
	}
	flush();
}

void Renderer::flush_blended()
{
	std::stable_sort(m_blended.begin(), m_blended.end(), [](const Blended &a, const Blended &b) { return a.key < b.key; });
	for (const Blended &b : m_blended) push(&m_bverts[size_t(b.first)], b.count, b.tex, kBlend | kFog, false);
	m_blended.clear();
	m_bverts.clear();
	flush();
}

void Renderer::push(const SVertex *v, int n, Texture *t, uint32_t how, bool flat)
{
	if (m_runs.empty() || m_runs.back().tex != t || m_runs.back().how != how || m_runs.back().flat != flat) m_runs.push_back({t, how, flat, int(m_stream.size()), 0});
	for (int k = 2; k < n; k++) { m_stream.push_back(v[0]); m_stream.push_back(v[k - 1]); m_stream.push_back(v[k]); }
	m_runs.back().count = int(m_stream.size()) - m_runs.back().first;
}

void Renderer::quad(const Corner3 c[4], Texture *t, uint32_t how)
{
	SVertex v[4];
	for (int k = 0; k < 4; k++)
	{
		const Vec3 p = c[k].p + m_cam.move;
		const uint8_t s = uint8_t(std::clamp(c[k].shade, 0.0f, 255.0f)), a = uint8_t(std::clamp(c[k].alpha, 0.0f, 255.0f));
		v[k] = {p.x, p.y, p.z, c[k].u * (t ? t->su : 0), c[k].v * (t ? t->sv : 0), {s, s, s, a}};
	}
	push(v, 4, t, how, false);
}
void Renderer::quad2d(const Corner2 c[4], Texture *t, uint32_t how)
{
	SVertex v[4];
	for (int k = 0; k < 4; k++)
		v[k] = {c[k].x, c[k].y, 0, c[k].u * (t ? t->su : 0), c[k].v * (t ? t->sv : 0), {uint8_t(c[k].rgba), uint8_t(c[k].rgba >> 8), uint8_t(c[k].rgba >> 16), uint8_t(c[k].rgba >> 24)}};
	push(v, 4, t, how | kNoDepthTest | kNoDepthWrite, true);
}

void Renderer::state(uint32_t how)
{
	if (how & kNoDepthTest) glDisable(GL_DEPTH_TEST);
	else glEnable(GL_DEPTH_TEST);
	glDepthMask(how & kNoDepthWrite ? GL_FALSE : GL_TRUE);
	if (how & (kBlend | kAdd)) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, how & kAdd ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA); }
	else glDisable(GL_BLEND);
}

void Renderer::flush()
{
	if (m_runs.empty()) return;
	glUseProgram(m_sprog);
	glDisable(GL_CULL_FACE);
	glBindVertexArray(m_svao);
	glBindBuffer(GL_ARRAY_BUFFER, m_svbo);
	glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(m_stream.size() * sizeof(SVertex)), m_stream.data(), GL_STREAM_DRAW);
	glUniform3f(m_su.fog, float(m_fogrgb >> 16 & 255) / 255, float(m_fogrgb >> 8 & 255) / 255, float(m_fogrgb & 255) / 255);
	static const float flat[16] = {2.0f / 512, 0, 0, 0, 0, -2.0f / 384, 0, 0, 0, 0, 1, 0, -1, 1, 0, 1};
	int was = -1;
	for (const Run &r : m_runs)
	{
		if (was != int(r.flat)) { glUniformMatrix4fv(m_su.vp, 1, GL_FALSE, r.flat ? flat : m_vp); was = r.flat; }
		glUniform1f(m_su.tex, r.how & kFog ? 1.0f : 0.0f);
		state(r.how);
		glBindTexture(GL_TEXTURE_2D, r.tex ? r.tex->id : m_white);
		glDrawArrays(GL_TRIANGLES, r.first, r.count);
		triangles += r.count / 3;
		draws++;
	}
	glDepthMask(GL_TRUE);
	m_runs.clear();
	m_stream.clear();
}

// Animate: a texture that slides (10 / 20) or steps through its pictures, by the time a frame takes
void Renderer::animate(GpuModel &g, float fps)
{
	for (const auto &l : g.loose)
	{
		const Face &f = g.model->faces[size_t(l.face)];
		if (f.anim < 0) continue;
		const size_t i = size_t(f.anim);
		Anim &a = g.anims[i];
		if ((a.raw_i[0] & 1) || g.anim_hidden[i]) continue;
		Corner *c = &g.anim_uv[i * 4];
		float du = 0, dv = 0;
		int &flags = a.raw_i[0];
		const int was = flags;
		auto slide = [&](float at, float size, float speed, float low, float high) {
			float d = speed / fps;
			if (!(was & 4))
			{
				const float to = at + size + d;
				if (high <= to) { if (was & 8) { flags |= 4; d -= 2 * (to - high); } if (was & 2) flags |= 1; }
			}
			else
			{
				d = -d;
				if (at + d <= low) { if (was & 8) { flags &= ~4; d += 2 * (low - at - d); } if (was & 2) flags |= 1; }
			}
			return d;
		};
		if (was & 0x10) du = slide(c[0].u, a.raw[1], a.raw[3], a.raw[5], a.raw[7]);
		if (was & 0x20) dv = slide(c[0].v, a.raw[2], a.raw[4], a.raw[6], a.raw[8]);
		if (!(was & 0x30))
		{
			const int across = std::max(1, int((256.0f * float(l.tex->w) / float(std::max(l.tex->w, l.tex->h)) - a.raw[5] + 0.01f) / a.raw[1]));
			if (was & 0xc0)
			{
				if (--a.raw_i[8] < 1)
				{
					if (a.raw_i[7] > ((was & 0x40) ? 2 : 1)) { g.anim_hidden[i] = 1; continue; }
					a.raw_i[8] = 90;
					a.raw[4] = 1;
				}
			}
			else a.raw[4] += a.raw[3] / fps;
			const int n = int(a.raw[4]), frames = a.raw_i[8];
			if (n >= 1)
			{
				a.raw[4] -= float(n);
				int step = n;
				if (!(was & 4))
				{
					if (frames <= a.raw_i[7] + n)
					{
						if (was & 8) { step = n - 2 * (a.raw_i[7] + n - frames + 1); flags |= 4; }
						if (was & 2) { a.raw[4] = 0; flags |= 1; if (!(was & 8)) a.raw_i[7] = -step; }
					}
				}
				else
				{
					step = -n;
					if (a.raw_i[7] <= n)
					{
						if (was & 8) { step = a.raw_i[7] * 2 - 3 * n; flags &= ~4; }
						if (was & 2) { a.raw[4] = 0; flags |= 1; if (!(was & 8)) a.raw_i[7] = frames - (step + 1); }
					}
				}
				if (step)
				{
					int &at = a.raw_i[7];
					at += step;
					if (at < 0) at += frames;
					else if (at >= frames && !(was & 0xc0)) at -= frames;
					int k0 = 0;
					for (int k = 1; k < f.corners; k++) if (c[k].u < c[k0].u || c[k].v < c[k0].v) k0 = k;
					du = float(at % across) * a.raw[1] + a.raw[5] - c[k0].u;
					dv = float(at / across) * a.raw[2] + a.raw[6] - c[k0].v;
				}
			}
		}
		if (du != 0 || dv != 0) for (int k = 0; k < f.corners; k++) { c[k].u += du; c[k].v += dv; }
	}
}

}   // namespace cs
