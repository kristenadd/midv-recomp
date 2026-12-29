// The drawing calls the game makes. The board's texture memory is kept as it was (the game places its textures in it by itself);
// what is bound from it becomes an OpenGL texture, thrown away when that memory is written again.
#include "gfx.h"
#include "../gl.h"
#include "../texture.h"
#include "game.h"
#include "host.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <mutex>

namespace game {
GfxStats g_gfx;
namespace {

constexpr uint32_t kTexMemory = 0x400000;

struct Combine { uint8_t fn, factor, local, other, invert; bool operator==(const Combine &) const = default; };
struct State
{
	Combine colour{3, 3, 1, 1, 0}, alpha{2, 8, 0, 2, 0};
	uint8_t src = 4, dst = 0, depth_mode = 2, depth_fn = 1, depth_mask = 1, colour_mask = 1, ref = 5, clamp_s = 0, clamp_t = 0, sharp = 0;
	uint32_t constant = 0xffffffffu;
	bool operator==(const State &) const = default;
};
struct Tex { GLuint id; uint32_t from, to; float su, sv; bool keyed; uint8_t clamp; bool sharp = false; int w = 0, h = 0; };
struct V { float x, y, oow, s, t; uint8_t c[4]; };
struct Part { float s0 = -1e6f, t0 = -1e6f, s1 = 1e6f, t1 = 1e6f; bool operator==(const Part &) const = default; };   // of a texture, 0 to 1 across it
struct Run { State st; Tex *tex; int first, count; Part part; };
struct Prog { GLuint id; GLint constant, fog, ref, keyed, solid, part, whole; };

std::vector<uint8_t> s_mem(kTexMemory);
std::map<uint64_t, Tex> s_texs;                                    // by address, palette and key colour
State s_st;
Part s_part;                                                       // what the flat picture being drawn takes of its texture
bool s_flat = false;                                               // (a flat picture is being drawn)
Tex *s_tex = nullptr;
std::vector<V> s_v;
std::vector<Run> s_runs;
std::map<uint64_t, Prog> s_progs;
GLuint s_vao, s_vbo, s_fbo, s_colour, s_depth, s_fogtex, s_white, s_post, s_post_vao;
int s_w = 512, s_h = 384; GLint s_post_plain, s_post_ramp;
// At 512 x 384 the flat pictures do not go into the picture but over it, at the size it is shown (s_over_w): the girls' 128 x 256 dots, the
// tilted lever's, have no room in it. From a picture's first flat one on everything is drawn there, over the picture enlarged (raise()).
GLuint s_over_fbo, s_over_colour, s_over_depth; int s_over_w = 0, s_over_h = 0, s_over_made = 0, s_shown_w = 0, s_shown_h = 0;
bool s_over = false, s_over_deep = false, s_done = false;          // (drawing over it; its depths taken along; the picture was shown)
uint8_t s_fog[64]; uint32_t s_fogrgb = 0;

const char *kVs = CS_GLSL
	"layout(location=0) in vec3 a_pos; layout(location=1) in vec2 a_st; layout(location=2) in vec4 a_col;\n"
	"out vec2 v_st; out vec4 v_col;\n"
	"void main() { float w = 1.0 / a_pos.z; v_st = a_st * w; v_col = a_col * w;\n"
	"  gl_Position = vec4((a_pos.x / 256.0 - 1.0) * w, (a_pos.y / 192.0 - 1.0) * w, w - 2.0 * 0.5, w); }\n";
const char *kPostVs = CS_GLSL
	"out vec2 v_uv; void main() { vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1); v_uv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
// the board's video gamma (33 points a colour, straight between them); a picture of 512 x 384 is enlarged as plain dots of one size (u_plain), like kSharp
const char *kPostFs = CS_GLSL
	"in vec2 v_uv; uniform sampler2D u_tex; uniform float u_plain, u_ramp; out vec4 o;\n"
	"vec3 ramp(vec3 c) { return min((28.0 + 0.89 * 255.0 * pow(c, vec3(1.0 / 1.4, 1.0 / 1.19, 1.0 / 1.4))) / 255.0, 1.0); }\n"
	"void main() { vec2 uv = v_uv;\n"
	"  if (u_plain > 0.5) { vec2 size = vec2(textureSize(u_tex, 0)), p = uv * size, e = floor(p + 0.5); uv = (e - 0.5 + clamp((p - e) / max(fwidth(p), vec2(1e-4)) + 0.5, 0.0, 1.0)) / size; }\n"
	"  vec3 c = texture(u_tex, uv).rgb; if (u_ramp < 0.5) { o = vec4(c, 1.0); return; } vec3 a = floor(c * 32.0 * 255.0 / 256.0); vec3 f = c * 32.0 * 255.0 / 256.0 - a;\n"
	"  o = vec4(mix(ramp(a / 32.0), ramp((a + 1.0) / 32.0), f), 1.0); }\n";

GLuint shader(GLenum type, const std::string &src, std::string &err)
{
	const GLuint s = glCreateShader(type); const char *p = src.c_str();
	glShaderSource(s, 1, &p, nullptr); glCompileShader(s);
	GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) { char log[2048]; glGetShaderInfoLog(s, sizeof log, nullptr, log); err = log; }
	return s;
}
GLuint program(const std::string &vs, const std::string &fs, std::string &err)
{
	const GLuint p = glCreateProgram(), v = shader(GL_VERTEX_SHADER, vs, err), f = shader(GL_FRAGMENT_SHADER, fs, err);
	glAttachShader(p, v); glAttachShader(p, f); glLinkProgram(p); glDeleteShader(v); glDeleteShader(f);
	GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok && err.empty()) { char log[2048]; glGetProgramInfoLog(p, sizeof log, nullptr, log); err = log; }
	return p;
}
// The flat pictures (the instruments, the menus) and the flag girls were made for 512 x 384; drawn larger, the chip's straight blend
// between their dots is a blur. Here every dot is a plain square, all of the same size whatever the scale (2.5 on the cabinet): only
// a dot of the screen that lies across the border of two shares their colours, by how much of it is in each. Many pictures lie side by
// side in one texture: nothing is taken from beyond the part that is drawn (u_part). At 512 x 384 itself (u_whole) most are
// drawn dot for dot (whole_dots); in the stretched and the turned ones (the girls, the wheel, the needle) each dot of the screen is the
// average of what it covers: whole dots there would be doubled here and left out there.
const char *kSharp =
	"vec4 sharp(vec2 st) {\n"
	"  vec2 size = vec2(textureSize(u_tex, 0)), p = st * size;\n"
	"  vec2 dx = dFdx(p), dy = dFdy(p), d = max(abs(dx) + abs(dy), vec2(1e-4)), lo = floor(u_part.xy * size + 0.01), hi = max(ceil(u_part.zw * size - 0.01) - 1.0, lo);\n"
	"  vec4 plain = texture(u_tex, st);\n"
	"  if (u_whole > 0.5) { if (max(d.x, d.y) > 1.01 || abs(dx.y) + abs(dy.x) > 0.01) {\n"
	"    vec4 sum = vec4(0.0); float a = 0.0;\n"
	"    for (int i = 0; i < 16; i++) { vec2 q = (vec2(i & 3, i >> 2) - 1.5) / 4.0; vec4 t = texelFetch(u_tex, ivec2(clamp(floor(p + dx * q.x + dy * q.y), lo, hi)), 0); float s = max(t.a, u_solid); a += t.a; sum += vec4(t.rgb * s, s); }\n"
	"    return vec4(sum.a > 0.03 ? sum.rgb / sum.a : plain.rgb, a / 16.0); } }\n"
	"  else if (max(d.x, d.y) > 1.0) return plain;\n"
	"  vec2 e = floor(p + 0.5), f = clamp((p - e) / d + 0.5, 0.0, 1.0); vec4 sum = vec4(0.0); float a = 0.0;\n"
	"  for (int i = 0; i < 4; i++) { vec2 q = vec2(i & 1, i >> 1), g = mix(1.0 - f, f, q); float w = g.x * g.y;\n"
	"    vec4 t = textureLod(u_tex, (clamp(e + q - 1.0, lo, hi) + 0.5) / size, 0.0); float s = w * max(t.a, u_solid); a += w * t.a; sum += vec4(t.rgb * s, s); }\n"
	"  return vec4(sum.a > 0.002 ? sum.rgb / sum.a : plain.rgb, a); }\n";
// how the chip puts texture, corner colour and constant together, written out as a shader
std::string combined(const Combine &c, bool rgb)
{
	const std::string x = rgb ? ".rgb" : ".a", T = rgb ? "vec3" : "float";
	const std::string factor[16] = {"0.0", "local" + x, "other.a", "local.a", "t.a", "0.0", "0.0", "0.0", "1.0", "(1.0 - local" + x + ")", "(1.0 - other.a)", "(1.0 - local.a)", "(1.0 - t.a)", "1.0", "1.0", "1.0"};
	const std::string f = T + "(" + factor[c.factor & 15] + ")", l = "local" + x, o = "other" + x;
	std::string e;
	switch (c.fn)
	{
	case 0: e = T + "(0.0)"; break;
	case 1: e = l; break;
	case 2: e = T + "(local.a)"; break;
	case 3: e = f + " * " + o; break;
	case 4: e = f + " * " + o + " + " + l; break;
	case 5: e = f + " * " + o + " + " + T + "(local.a)"; break;
	case 6: e = f + " * (" + o + " - " + l + ")"; break;
	case 7: e = f + " * (" + o + " - " + l + ") + " + l; break;
	case 8: e = f + " * (" + o + " - " + l + ") + " + T + "(local.a)"; break;
	case 9: e = "-" + f + " * " + l + " + " + l; break;
	default: e = "-" + f + " * " + l + " + " + T + "(local.a)"; break;
	}
	e = "clamp(" + e + ", 0.0, 1.0)";
	return c.invert ? "(1.0 - " + e + ")" : e;
}
Prog &prog(const State &s)
{
	uint64_t k = 0; for (const Combine &c : {s.colour, s.alpha}) k = k << 20 | c.fn << 16 | c.factor << 12 | c.local << 8 | c.other << 4 | c.invert;
	k |= uint64_t(s.sharp) << 40;
	const auto it = s_progs.find(k);
	if (it != s_progs.end()) return it->second;
	const char *local[2] = {"col", "u_const"}, *other[3] = {"col", "t", "u_const"};
	const std::string fs = std::string(CS_GLSL) +
		"in vec2 v_st; in vec4 v_col; uniform sampler2D u_tex, u_fogtab; uniform vec4 u_const; uniform vec3 u_fog; uniform float u_ref, u_keyed, u_solid, u_whole; uniform vec4 u_part; out vec4 o;\n" +
		(s.sharp ? kSharp : "") +
		"vec3 fogged(vec3 c) {\n"
		"  float iw = clamp(gl_FragCoord.w, 1.6e-5, 0.99999); float e = floor(-log2(iw)); float m = iw * exp2(e + 1.0);\n"
		"  return mix(c, u_fog, texture(u_fogtab, vec2((4.0 * (e + 2.0 - m) + 0.5) / 64.0, 0.5)).r);\n}\n"
		"void main() {\n"
		"  vec4 t = " + (s.sharp ? "sharp" : "texture") + (s.sharp ? "(v_st)" : "(u_tex, v_st)") + "; if (u_keyed > 0.5 && t.a < 0.02) discard;\n"
		"  vec4 col = v_col * gl_FragCoord.w;\n"
		"  vec4 local = vec4(" + local[s.colour.local & 1] + ".rgb, " + local[s.alpha.local & 1] + ".a);\n"
		"  vec4 other = vec4(" + other[std::min<int>(s.colour.other, 2)] + ".rgb, " + other[std::min<int>(s.alpha.other, 2)] + ".a);\n"
		"  float a = " + combined(s.alpha, false) + "; if (a <= u_ref) discard;\n"
		"  o = vec4(fogged(" + combined(s.colour, true) + "), a);\n}\n";
	if (g_host.trace) std::fprintf(stderr, "SHADER 0x%llx\n", (unsigned long long)k);
	std::string err; const GLuint p = program(kVs, fs, err);
	if (!err.empty()) { std::fprintf(stderr, "shader: %s\n%s\n", err.c_str(), fs.c_str()); std::abort(); }
	glUseProgram(p);
	glUniform1i(glGetUniformLocation(p, "u_tex"), 0); glUniform1i(glGetUniformLocation(p, "u_fogtab"), 1);
	return s_progs[k] = Prog{p, glGetUniformLocation(p, "u_const"), glGetUniformLocation(p, "u_fog"), glGetUniformLocation(p, "u_ref"), glGetUniformLocation(p, "u_keyed"), glGetUniformLocation(p, "u_solid"), glGetUniformLocation(p, "u_part"), glGetUniformLocation(p, "u_whole")};
}
GLenum blend(int f) { static const GLenum k[8] = {GL_ZERO, GL_SRC_ALPHA, GL_SRC_COLOR, GL_DST_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE_MINUS_SRC_COLOR, GL_ONE_MINUS_DST_ALPHA}; return k[f & 7]; }

void onto() { glBindFramebuffer(GL_FRAMEBUFFER, s_over ? s_over_fbo : s_fbo); if (s_over) glViewport(0, 0, s_over_w, s_over_h); else glViewport(0, 0, s_w, s_h); }
void enlarged(bool ramp)                                           // the picture so far, over all of the viewport
{
	glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glColorMask(1, 1, 1, 1);
	glUseProgram(s_post); glUniform1f(s_post_plain, !s_over && s_w <= 512 && g_host.sharp); glUniform1f(s_post_ramp, ramp);
	glBindVertexArray(s_post_vao); glBindTexture(GL_TEXTURE_2D, s_over ? s_over_colour : s_colour); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
void flush()
{
	if (s_runs.empty()) { s_v.clear(); return; }
	if (s_over && !s_over_deep) for (const Run &r : s_runs) if (r.st.depth_mode && r.st.depth_fn != 7)
	{
		s_over_deep = true; glDisable(GL_SCISSOR_TEST);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, s_fbo); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_over_fbo); glDepthMask(GL_TRUE);
		glBlitFramebuffer(0, 0, s_w, s_h, 0, 0, s_over_w, s_over_h, GL_DEPTH_BUFFER_BIT, GL_NEAREST); break;
	}
	onto();
	glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
	glBindVertexArray(s_vao); glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
	glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(s_v.size() * sizeof(V)), s_v.data(), GL_STREAM_DRAW);
	const Prog *was = nullptr; const Tex *tex = nullptr; bool first = true;
	for (const Run &r : s_runs)
	{
		const State &s = r.st; const Prog &p = prog(s);
		if (&p != was) { glUseProgram(p.id); was = &p; glUniform3f(p.fog, float(s_fogrgb >> 16 & 255) / 255, float(s_fogrgb >> 8 & 255) / 255, float(s_fogrgb & 255) / 255); }
		glUniform4f(p.constant, float(s.constant >> 16 & 255) / 255, float(s.constant >> 8 & 255) / 255, float(s.constant & 255) / 255, float(s.constant >> 24) / 255);
		glUniform1f(p.ref, (float(s.ref) + 0.5f) / 255); glUniform1f(p.keyed, r.tex && r.tex->keyed);
		if (s.sharp) glUniform1f(p.whole, !s_over && s_w <= 512), glUniform4f(p.part, r.part.s0, r.part.t0, r.part.s1, r.part.t1), glUniform1f(p.solid, s.src == 4 && s.dst == 0 && !r.tex->keyed);   // (its clear parts are drawn all the same: the digits)
		if (s.src == 4 && s.dst == 0) glDisable(GL_BLEND); else { glEnable(GL_BLEND); glBlendFunc(blend(s.src), blend(s.dst)); }
		if (!s.depth_mode || (s.depth_fn == 7 && !s.depth_mask)) glDisable(GL_DEPTH_TEST); else { glEnable(GL_DEPTH_TEST); glDepthFunc(GLenum(GL_NEVER + (s.depth_fn & 7))); }
		glDepthMask(s.depth_mask && s.depth_mode);
		glColorMask(s.colour_mask, s.colour_mask, s.colour_mask, GL_TRUE);
		if (r.tex != tex || first) { glBindTexture(GL_TEXTURE_2D, r.tex ? r.tex->id : s_white); tex = r.tex; }
		if (r.tex && r.tex->clamp != (s.clamp_s | s.clamp_t << 1))
		{
			r.tex->clamp = uint8_t(s.clamp_s | s.clamp_t << 1);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, s.clamp_s ? GL_CLAMP_TO_EDGE : GL_REPEAT);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, s.clamp_t ? GL_CLAMP_TO_EDGE : GL_REPEAT);
		}
		glDrawArrays(GL_TRIANGLES, r.first, r.count);
		first = false; g_gfx.draws++; g_gfx.triangles += r.count / 3;
	}
	s_runs.clear(); s_v.clear();
}
void target(GLuint fbo, GLuint colour, GLuint depth, int w, int h);
void raise()
{
	flush(); s_over_w = s_shown_w; s_over_h = s_shown_h;
	if (!s_over_fbo) { glGenFramebuffers(1, &s_over_fbo); glGenTextures(1, &s_over_colour); glGenRenderbuffers(1, &s_over_depth); }
	if (s_over_made != s_over_w) { s_over_made = s_over_w; target(s_over_fbo, s_over_colour, s_over_depth, s_over_w, s_over_h); }
	glBindFramebuffer(GL_FRAMEBUFFER, s_over_fbo); glViewport(0, 0, s_over_w, s_over_h); glDisable(GL_SCISSOR_TEST);
	enlarged(false); s_over = true; s_over_deep = false;
}
void next_picture() { if (s_done) { s_done = false; if (s_over) flush(), s_over = false; } }
void want(int corners)
{
	next_picture();
	s_st.sharp = g_host.sharp && s_tex && (s_flat || s_tex->sharp);
	if (s_st.sharp && !s_over && s_w <= 512 && s_shown_w > s_w) raise();
	if (s_runs.empty() || s_runs.back().tex != s_tex || !(s_runs.back().st == s_st) || (s_st.sharp && !(s_runs.back().part == s_part))) s_runs.push_back({s_st, s_tex, int(s_v.size()), 0, s_part});
	s_runs.back().count += corners;
}
V *more(int corners) { want(corners); const size_t n = s_v.size(); s_v.resize(n + size_t(corners)); return &s_v[n]; }
uint8_t c8(float v) { return uint8_t(v > 0 ? v < 255 ? v + 0.5f : 255.0f : 0.0f); }
// a corner: x y z r g b 1/z a 1/w s/w t/w 1/w
V corner(const float *p)
{
	const float su = s_tex ? s_tex->su : 0, sv = s_tex ? s_tex->sv : 0;
	return {p[0], p[1], p[8] > 1e-7f ? p[8] : 1e-7f, p[9] * su, p[10] * sv, {c8(p[3]), c8(p[4]), c8(p[5]), c8(p[7])}};
}
// Most flat pictures are drawn one dot larger than what they take of the texture (a digit: 8 dots, from 61 to 68), so that none of
// their dots falls on one of the screen's. At 512 x 384 the far side takes one more: dot for dot. (Not the
// narrow ones, the small digits: they lie side by side in the texture, and the next one's edge would show; their last column is drawn twice.)
// The big digits (the time, the speed) are drawn two larger, 31 for 29: they end two dots of the screen earlier.
void whole_dots(V *v)
{
	const auto fit = [&](float V::*at, float V::*st, float n, float least, float &end) {
		float lo = 1e9f, hi = -1e9f, from = 1e9f, to = -1e9f;
		for (int k = 0; k < 3; k++) { const float x = v[k].*at, s = v[k].*st / v[k].oow * n; lo = std::min(lo, x); hi = std::max(hi, x); from = std::min(from, s); to = std::max(to, s); }
		for (int k = 0; k < 3; k++) { const float x = v[k].*at, s = v[k].*st / v[k].oow * n; if ((x > lo + 0.01f && x < hi - 0.01f) || (s > from + 0.01f && s < to - 0.01f)) return; }   // (turned)
		const float more = hi - lo - (to - from); const bool two = std::fabs(more - 2) < 0.01f && to - from > 14;
		if (to - from < 0.5f || (std::fabs(more - 1) > 0.01f && !two) || std::fabs(lo - std::round(lo)) > 0.01f) return;
		if (two) for (int k = 0; k < 3; k++) if (v[k].*at > hi - 0.01f) v[k].*at -= 2;
		if (two) return;
		for (int k = 0; k < 3; k++) if (v[k].*st / v[k].oow * n > to - 0.01f) v[k].*st += v[k].oow / n;
		if (to - from > least) end = std::min(1.0f, (to + 1) / n);
	};
	fit(&V::x, &V::s, float(s_tex->w), 14, s_part.s1); fit(&V::y, &V::t, float(s_tex->h), 0, s_part.t1);
}
void triangle(const float *a, const float *b, const float *c)
{
	if (!g_ram) return;
	V t[3] = {corner(a), corner(b), corner(c)};
	if (s_flat && s_w <= 512 && g_host.sharp && s_tex && s_tex->w) whole_dots(t);
	std::copy(t, t + 3, more(3));
}

// ---- texture memory ----
void sides(int large, int aspect, int &w, int &h)                  // of the largest level; aspect: 0 8:1 ... 3 1:1 ... 6 1:8
{
	w = h = 256 >> large;
	if (aspect < 3) h = std::max(1, h >> (3 - aspect)); else w = std::max(1, w >> (aspect - 3));
}
uint32_t bytes_of(int large, int small, int aspect, int format)
{
	uint32_t n = 0; int w, h; sides(large, aspect, w, h);
	for (int l = large; l <= small; l++, w = std::max(1, w / 2), h = std::max(1, h / 2)) n += uint32_t(w * h) * (format >= 8 ? 2 : 1);
	return n;
}
void written(uint32_t from, uint32_t to)
{
	for (auto it = s_texs.begin(); it != s_texs.end();)
	{
		if (it->second.from >= to || it->second.to <= from) { ++it; continue; }
		flush();
		if (s_tex == &it->second) s_tex = nullptr;
		glDeleteTextures(1, &it->second.id); it = s_texs.erase(it);
	}
}
void store(uint32_t at, const uint8_t *from, uint32_t n)
{
	if (at >= kTexMemory) return;
	n = std::min(n, kTexMemory - at);
	written(at, at + n); std::memcpy(&s_mem[at], from, n); g_gfx.uploads++;
}
// The textures of the next piece of road are all wanted in one picture (40 ms on the cabinet), but their files come some
// time before: the reader's thread takes them apart then, and each picture makes a few of them. They are found by what is in them.
struct Ahead { uint64_t content = 0; int large = 0, small = 0, w = 0, h = 0, age = 0; GLuint id = 0; std::vector<std::vector<uint32_t>> level; };
std::vector<Ahead> s_ahead, s_apart; std::mutex s_apart_lock;      // (s_apart: from the reader, under the lock)
uint64_t content(const uint8_t *t, uint32_t n, const int *info, const uint32_t *colours, bool keyed, uint32_t key)
{
	uint32_t a = 0x9e3779b9u ^ n, b = 0x85ebca6bu;
	const auto add = [&](uint32_t v) { a = (a ^ v) * 0x01000193u; a ^= a >> 15; b = (b + v) * 0xcc9e2d51u; b = b << 13 | b >> 19; };
	for (int i = 0; i < 4; i++) add(uint32_t(info[i]));
	add(keyed); add(keyed ? key & 0xffffff : 0); for (int i = 0; i < 256; i++) add(colours[i]);
	for (; n >= 4; n -= 4, t += 4) { uint32_t v; std::memcpy(&v, t, 4); add(v); }
	for (; n; n--) add(*t++);
	return uint64_t(a) << 32 | b;
}
void decode(Ahead &r, const uint8_t *t, int format, const uint32_t *colours, bool keyed, uint32_t key)
{
	int w = r.w, h = r.h;
	for (int l = r.large; l <= r.small; l++, w = std::max(1, w / 2), h = std::max(1, h / 2))
	{
		r.level.emplace_back(size_t(w * h)); cs::decode_texels(t, size_t(w * h), format, colours, keyed, key, r.level.back().data());
		t += uint32_t(w * h) * (format >= 8 ? 2 : 1);
	}
}
void make(Ahead &r)
{
	glGenTextures(1, &r.id); glBindTexture(GL_TEXTURE_2D, r.id); int w = r.w, h = r.h, l = 0;
	for (const auto &px : r.level) { glTexImage2D(GL_TEXTURE_2D, l++, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data()); w = std::max(1, w / 2); h = std::max(1, h / 2); }
	r.level.clear();
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, r.small - r.large);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, r.small > r.large ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
}
void take_apart() { std::lock_guard<std::mutex> l(s_apart_lock); for (Ahead &r : s_apart) s_ahead.push_back(std::move(r)); s_apart.clear(); }
Ahead *ahead(uint64_t c) { take_apart(); for (Ahead &r : s_ahead) if (r.content == c) return &r; return nullptr; }
void make_ahead()
{
	take_apart(); if (s_ahead.empty()) return;
	const int64_t until = g_host.micros() + 2000;
	for (Ahead &r : s_ahead) if (!r.id) { make(r); if (g_host.micros() > until) break; }
	for (size_t i = 0; i < s_ahead.size();)                             // (not wanted after all)
		if (++s_ahead[i].age > 1200) { if (s_ahead[i].id) glDeleteTextures(1, &s_ahead[i].id); s_ahead.erase(s_ahead.begin() + long(i)); } else i++;
}
Tex *bind(uint32_t at, const int *info, const uint8_t *table, uint32_t table_id, bool keyed, uint32_t key)
{
	const int small = info[0], large = info[1], aspect = info[2], format = info[3];
	const uint64_t k = uint64_t(at >> 3) | uint64_t(table_id) << 20 | uint64_t(keyed ? (key & 0xffffff) + 1 : 0) << 28 | uint64_t(format & 15) << 56 | uint64_t(large & 15) << 60;
	const auto it = s_texs.find(k);
	if (it != s_texs.end()) return &it->second;
	if (small < large || small > 8 || large < 0 || aspect < 0 || aspect > 6 || at + bytes_of(large, small, aspect, format) > kTexMemory) return nullptr;
	const int64_t t0 = g_host.micros();
	uint32_t colours[256] = {};
	if (format == 1 || format == 9) cs::yiq_table(table, colours);
	else if (format == 5 || format == 14) std::memcpy(colours, table, 1024);
	int w, h; sides(large, aspect, w, h);
	Tex t{0, at, at + bytes_of(large, small, aspect, format), 0, 0, keyed, 0};
	t.w = w; t.h = h; const float longer = float(std::max(w, h)); t.su = longer / (256.0f * float(w)); t.sv = longer / (256.0f * float(h));
	if (Ahead *r = ahead(content(&s_mem[at], bytes_of(large, small, aspect, format), info, colours, keyed, key)))
	{
		if (!r->id) make(*r);
		t.id = r->id; s_ahead.erase(s_ahead.begin() + (r - s_ahead.data()));
	}
	else
	{
		Ahead now; now.large = large; now.small = small; now.w = w; now.h = h; decode(now, &s_mem[at], format, colours, keyed, key);
		make(now); t.id = now.id;
	}
	g_gfx.bind_us += g_host.micros() - t0;
	return &(s_texs[k] = t);
}
void target(GLuint fbo, GLuint colour, GLuint depth, int w, int h)
{
	glBindTexture(GL_TEXTURE_2D, colour);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
	for (const GLenum p : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, p, GL_LINEAR);
	for (const GLenum p : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, p, GL_CLAMP_TO_EDGE);
	glBindRenderbuffer(GL_RENDERBUFFER, depth);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colour, 0);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
	glClearColor(0, 0, 0, 1); glDepthMask(GL_TRUE); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}
void target() { target(s_fbo, s_colour, s_depth, s_w, s_h); }

}   // namespace

void gfx_ahead(const uint8_t *f, size_t n)
{
	if (n < 0x434) return;
	int info[4]; std::memcpy(info, f + 8, 16); uint32_t key; std::memcpy(&key, f + 0x420, 4);
	const int small = info[0], large = info[1], aspect = info[2], format = info[3];
	if (small < large || small > 8 || large < 0 || aspect < 0 || aspect > 6 || format == 5 || format == 14) return;   // (palettes: the cars, before a race)
	const uint32_t bytes = bytes_of(large, small, aspect, format); if (n < 0x434 + bytes) return;
	uint32_t colours[256] = {}; if (format == 1 || format == 9) cs::yiq_table(f + 0x18, colours);
	const bool keyed = key != 0xffffffffu;
	Ahead r; r.large = large; r.small = small; sides(large, aspect, r.w, r.h);
	r.content = content(f + 0x434, bytes, info, colours, keyed, key); decode(r, f + 0x434, format, colours, keyed, key);
	std::lock_guard<std::mutex> l(s_apart_lock); s_apart.push_back(std::move(r));
}

bool gfx_init(int w, int h, std::string &err)
{
	s_w = w; s_h = h;
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glGenFramebuffers(1, &s_fbo); glGenTextures(1, &s_colour); glGenRenderbuffers(1, &s_depth); target();
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { err = "no framebuffer"; return false; }
	s_post = program(kPostVs, kPostFs, err); if (!err.empty()) return false;
	s_post_plain = glGetUniformLocation(s_post, "u_plain"); s_post_ramp = glGetUniformLocation(s_post, "u_ramp");
	glGenVertexArrays(1, &s_post_vao);
	glGenVertexArrays(1, &s_vao); glGenBuffers(1, &s_vbo); glBindVertexArray(s_vao); glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(V), reinterpret_cast<void *>(offsetof(V, x)));
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(V), reinterpret_cast<void *>(offsetof(V, s)));
	glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(V), reinterpret_cast<void *>(offsetof(V, c)));
	for (GLuint i = 0; i < 3; i++) glEnableVertexAttribArray(i);
	const uint32_t white = 0xffffffffu;
	glGenTextures(1, &s_white); glBindTexture(GL_TEXTURE_2D, s_white); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
	for (const GLenum p : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, p, GL_NEAREST);
	glGenTextures(1, &s_fogtex); glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, s_fogtex);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 64, 1, 0, GL_RED, GL_UNSIGNED_BYTE, s_fog);
	for (const GLenum p : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, p, GL_LINEAR);
	for (const GLenum p : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, p, GL_CLAMP_TO_EDGE);
	glActiveTexture(GL_TEXTURE0);
	// every way of putting colours together the game was seen to use: made now, a race would stop for one (50 ms on the cabinet)
	for (const uint64_t k : {0x3211028020ull, 0x3211034020ull, 0x3211038010ull, 0x3311028020ull, 0x3311031110ull, 0x3311034020ull, 0x3311038010ull, 0x3811031010ull, 0x3812028020ull, 0x3812038010ull,
		0x13211028020ull, 0x13211034020ull, 0x13211038010ull, 0x13311028020ull, 0x13311034020ull, 0x13311038010ull, 0x13812028020ull})
	{
		const auto of = [](uint32_t v) { return Combine{uint8_t(v >> 16 & 15), uint8_t(v >> 12 & 15), uint8_t(v >> 8 & 15), uint8_t(v >> 4 & 15), uint8_t(v & 15)}; };
		State st; st.colour = of(uint32_t(k >> 20 & 0xfffff)); st.alpha = of(uint32_t(k & 0xfffff)); st.sharp = k >> 40 & 1; prog(st);
	}
	return true;
}
void gfx_resize(int w, int h) { if (w == s_w && h == s_h) return; flush(); s_over = false; s_w = w; s_h = h; target(); }
void gfx_shown(int w, int h) { s_shown_w = w; s_shown_h = h; }
void gfx_present(int x, int y, int w, int h)
{
	flush();
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glColorMask(1, 1, 1, 1);
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	glViewport(x, y, w, h);
	enlarged(true);
}
void gfx_read(std::vector<uint8_t> &rgb, int &w, int &h)
{
	flush();
	GLuint f, t; glGenFramebuffers(1, &f); glGenTextures(1, &t); w = s_over ? s_over_w : s_w; h = s_over ? s_over_h : s_h;
	glBindTexture(GL_TEXTURE_2D, t); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
	glBindFramebuffer(GL_FRAMEBUFFER, f); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
	glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glColorMask(1, 1, 1, 1); glViewport(0, 0, w, h);
	enlarged(true);
	std::vector<uint8_t> px(size_t(w * h * 4)); glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
	rgb.resize(size_t(w * h * 3));
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int k = 0; k < 3; k++) rgb[size_t((y * w + x) * 3 + k)] = px[size_t(((h - 1 - y) * w + x) * 4 + k)];
	glDeleteFramebuffers(1, &f); glDeleteTextures(1, &t);
}

// ---- the game's calls ----
void grAlphaBlendFunction(W rs, W rd, W, W) { s_st.src = uint8_t(rs.u()); s_st.dst = uint8_t(rd.u()); }
void grAlphaCombine(W fn, W factor, W local, W other, W invert) { s_st.alpha = {uint8_t(fn.u()), uint8_t(factor.u()), uint8_t(local.u()), uint8_t(other.u()), uint8_t(invert.u())}; }
void grColorCombine(W fn, W factor, W local, W other, W invert) { s_st.colour = {uint8_t(fn.u()), uint8_t(factor.u()), uint8_t(local.u()), uint8_t(other.u()), uint8_t(invert.u())}; }
void grTexCombine(W, W, W, W, W, W, W) {}
void grAlphaTestReferenceValue(W v) { s_st.ref = uint8_t(v.u()); }
void grConstantColorValue(W c) { s_st.constant = c.u(); }
void grDepthBufferFunction(W fn) { s_st.depth_fn = uint8_t(fn.u() & 7); }
void grDepthBufferMode(W m) { s_st.depth_mode = uint8_t(m.u()); }
void grDepthMask(W on) { s_st.depth_mask = on.u() != 0; }
void grColorMask(W on, W) { s_st.colour_mask = on.u() != 0; }
void grTexClampMode(W, W s, W t) { s_st.clamp_s = s.u() != 0; s_st.clamp_t = t.u() != 0; }
void grFogTable(W t)
{
	if (!std::memcmp(t.p<uint8_t>(), s_fog, 64)) return;
	flush(); std::memcpy(s_fog, t.p<uint8_t>(), 64);
	glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, s_fogtex);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 1, GL_RED, GL_UNSIGNED_BYTE, s_fog); glActiveTexture(GL_TEXTURE0);
}
void grFogColorValue(W c) { if (c.u() != s_fogrgb) { flush(); s_fogrgb = c.u(); } }
void grBufferClear(W colour, W, W)
{
	flush(); next_picture();
	if (s_st.colour_mask && s_st.depth_mask) s_over = false; else if (s_st.depth_mask) s_over_deep = true;
	onto(); glDisable(GL_SCISSOR_TEST);
	const uint32_t c = colour.u(); glClearColor(float(c >> 16 & 255) / 255, float(c >> 8 & 255) / 255, float(c & 255) / 255, 1);
	glDepthMask(GL_TRUE); glColorMask(1, 1, 1, 1);
	// (the masks hold for the chip's clearing too)
	glClear((s_st.colour_mask ? GL_COLOR_BUFFER_BIT : 0u) | (s_st.depth_mask ? GL_DEPTH_BUFFER_BIT : 0u));
}
uint grBufferSwap(W interval)
{
	flush(); if (interval.i() > 0) make_ahead();
	if (g_host.present) g_host.present(interval.i());
	s_done = true;
	pump();
	// (the board needed two pictures' time for one with a road in it, nearly always; to compare with it)
	if (interval.i() > 0 && on_road() && g_host.board_pace) while (G(int, k_frame_ctr) < 2) idle();
	return 0;
}
uint grBufferNumPending() { pump(); return 0; }
uint grSstVideoLine() { return uint(g_host.micros() % 16667 * 400 / 16667); }
// (its corners are short ones: x y shade s/w t/w 1/w; the shade goes where the corner's alpha does)
static V short_corner(const float *p, float su, float sv) { return {p[0], p[1], p[5] > 1e-7f ? p[5] : 1e-7f, p[3] * su, p[4] * sv, {255, 255, 255, c8(p[2])}}; }
void agcDrawTriangle(W a, W b, W c)
{
	const float su = s_tex ? s_tex->su : 0, sv = s_tex ? s_tex->sv : 0; V *v = more(3);
	for (const W &w : {a, b, c}) *v++ = short_corner(w.p<float>(), su, sv);
}
// The see-through faces, farthest first (0x8004bdc8): 0xd0 bytes each, how far, texture (+4 | +0xc8), corners (+8, six numbers
// each), how many (+0xcc). The game sorted the records themselves.
void DrawAlphaFaces()
{
	const int n = G(int, k_alpha_count); if (!n) return;
	grAlphaBlendFunction(1, 5, 4, 0); grAlphaCombine(3, 8, 0, 1, 0);
	struct At { float far; int i; }; static std::vector<At> at; at.clear();
	const uint32_t first = 0x8034a590;
	for (int i = 0; i < n; i++) at.push_back({G(float, first + uint32_t(i) * 0xd0), i});
	std::stable_sort(at.begin(), at.end(), [](const At &a, const At &b) { return a.far < b.far; });
	for (const At &a : at)
	{
		const uint32_t r = first + uint32_t(a.i) * 0xd0; const uint what = G(uint, r + 4) | G(uint, r + 0xc8);
		if (G(uint, 0x806dd524) != what) SetTexSource(what, 0, 0, 0);
		const int corners = G(int, r + 0xcc); if (corners < 3) continue;
		const float su = s_tex ? s_tex->su : 0, sv = s_tex ? s_tex->sv : 0, *p = &G(float, r + 8);
		V *v = more((corners - 2) * 3); const V c0 = short_corner(p, su, sv); V was = short_corner(p + 6, su, sv);
		for (int k = 2; k < corners; k++) { const V now = short_corner(p + k * 6, su, sv); *v++ = c0; *v++ = was; *v++ = now; was = now; }
	}
	grAlphaBlendFunction(4, 0, 4, 0); grAlphaCombine(2, 8, 0, 2, 0);
	G(int, k_alpha_count) = 0;
}
static void part_of(const float *p, bool first)
{
	const float s = p[9] * (s_tex ? s_tex->su : 0), t = p[10] * (s_tex ? s_tex->sv : 0); Part &r = s_part;
	if (first) r = {s, t, s, t}; else r = {std::min(r.s0, s), std::min(r.t0, t), std::max(r.s1, s), std::max(r.t1, t)};
}
void grDrawTriangle(W a, W b, W c)
{
	const float *p = a.p<float>(), *q = b.p<float>(), *r = c.p<float>();
	part_of(p, true); part_of(q, false); part_of(r, false); s_flat = true; triangle(p, q, r); s_flat = false; s_part = {};
}   // (the roads and cars: agcDrawTriangle)
void grDrawPlanarPolygon(W n, W index, W corners)
{
	const int *i = index.p<int>(); const float *v = corners.p<float>();
	s_flat = index.u() == 0x800f9244 || index.u() == 0x800f9254;       // (the girls at the start and the finish, moving and still; the others: films)
	if (s_flat) for (int k = 0; k < n.i(); k++) part_of(v + i[k] * 15, k == 0);
	for (int k = 2; k < n.i(); k++) triangle(v + i[0] * 15, v + i[k - 1] * 15, v + i[k] * 15);
	s_flat = false; s_part = {};
}
void grDrawLine(W a, W b)
{
	V p = corner(a.p<float>()), q = corner(b.p<float>()); float dx = q.x - p.x, dy = q.y - p.y; const float l = std::sqrt(dx * dx + dy * dy);
	if (l < 1e-3f) return;
	dx *= 0.5f / l; dy *= 0.5f / l;
	V c[4] = {p, p, q, q}; c[0].x -= dy; c[0].y += dx; c[1].x += dy; c[1].y -= dx; c[2].x += dy; c[2].y -= dx; c[3].x -= dy; c[3].y += dx;
	want(6); for (const int k : {0, 1, 2, 0, 2, 3}) s_v.push_back(c[k]);
}
void grDrawPoint(W a)
{
	const V p = corner(a.p<float>()); V c[4] = {p, p, p, p}; c[1].x++; c[2].x++; c[2].y++; c[3].y++;
	want(6); for (const int k : {0, 1, 2, 0, 2, 3}) s_v.push_back(c[k]);
}
uint grTexCalcMemRequired(W small, W large, W aspect, W format) { return (bytes_of(large.i(), small.i(), aspect.i(), format.i()) + 7) & ~7u; }
void grTexDownloadMipMap(W, W address, W, W info)
{
	const int *i = info.p<int>();
	store(address.u(), host(uint32_t(i[4])), bytes_of(i[1], i[0], i[2], i[3]));
}
void grTexDownloadMipMapLevelPartial(W, W address, W lod, W large, W aspect, W format, W, W data, W start, W end)
{
	uint32_t at = address.u(); if (lod.i() > large.i()) at += bytes_of(large.i(), lod.i() - 1, aspect.i(), format.i());
	int w, h; sides(lod.i(), aspect.i(), w, h);
	if (aspect.i() < 3) { sides(large.i(), aspect.i(), w, h); } else sides(large.i(), aspect.i(), w, h);
	const int d = lod.i() - large.i(); w = std::max(1, w >> d);
	const uint32_t row = uint32_t(w) * (format.i() >= 8 ? 2 : 1);
	store(at + row * start.u(), data.p<uint8_t>(), row * (end.u() - start.u() + 1));
}
void grTexSource(W, W address, W, W info) { static const uint8_t none[1024] = {}; s_tex = bind(address.u(), info.p<int>(), none, 0, false, 0); }

static Tex *bind_record(uint32_t r, int palette)
{
	const int *info = P<int>(r + 0x10, 0).operator->();
	const int format = info[3]; int key = G(int, r + 0xa8); const uint8_t *table = host(r + 0x24); uint32_t id = 0;
	if (format == 5 || format == 14)
	{
		const int count = G(int, r + 0x24), size = G(int, r + 0x28), k = std::max(0, std::min(palette, count - 1));
		const uint32_t at = G(uint, r + 0x2c) + uint32_t(k * size * 4); id = uint32_t(k) + 1;
		if (key != -1) key = G(int, at + uint32_t(key) * 4);
		table = host(at);
	}
	return bind(G(uint, r + 0xac), info, table, id, key != -1, uint32_t(key));
}
// one of the game's textures, by its number; the palette's in the upper half
void SetTexSource(W what, W, W, W)
{
	const int n = what.i() & 0xffff; uint &now = G(uint, 0x806dd524);
	if (now == what.u() && s_tex) return;
	if (what.i() < 0 || n > 0x200) { std::fprintf(stderr, "texture %d?\n", what.i()); return; }
	now = what.u();
	const uint32_t r = k_texture + uint32_t(n) * 0xb0; s_tex = bind_record(r, what.i() >> 16);
	if (s_tex) s_tex->sharp = !std::strncmp(P<char>(r, 0).operator->(), "chrm", 4);   // (the girls in the ending)
	const bool water = (G(uint, k_p) & 2) && !std::strncmp(P<char>(r, 0).operator->(), "water", 5);
	if (water == ((G(uint, k_p) & 1) != 0)) return;
	grDepthMask(!water); G(uint, k_p) = water ? G(uint, k_p) | 1 : G(uint, k_p) & ~1u;
}
uint gu3dfLoad(W, W) { return 0; }

void gfx_textures_from_ram()                                       // (to draw a moment taken from the original's memory)
{
	const std::string track = std::string(P<char>(0x80118378, 0).operator->()); std::vector<std::string> all = g_host.disk->list("", ".fxb");
	for (uint32_t n = 0; n < 0x200; n++)
	{
		const uint32_t r = k_texture + n * 0xb0; const char *name = P<char>(r, 0).operator->(); if (!*name) continue;
		cs::Bytes b; const std::string f = cs::lower(name) + ".fxb";
		for (const std::string &dir : {track.substr(0, track.find('/')) + "/3df/", std::string("3df/"), std::string("newcars/3df/"), std::string("j3df/"), std::string("score/"), std::string("start/")}) if (g_host.disk->read(dir + f, b)) break;
		const int *i = P<int>(r + 0x10, 0).operator->();
		if (b.size() < 0x434) { std::fprintf(stderr, "no texture %s\n", name); continue; }
		store(G(uint, r + 0xac), b.data() + 0x434, std::min(uint32_t(b.size() - 0x434), bytes_of(i[1], i[0], i[2], i[3])));
	}
	G(uint, 0x806dd524) = 0xffffffffu;
}

}   // namespace game
