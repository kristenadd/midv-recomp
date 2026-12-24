// Cruis'n Exotica's Zeus 2 on OpenGL ES (zeus2_gles.h)
#include "zeus2_gles.h"
#include "../platform/os.h"

#include <GLES3/gl32.h>
#ifdef __ANDROID__
#include <android/log.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>

namespace {

void say(const char *what, const char *text)
{
#ifdef __ANDROID__
	__android_log_print(ANDROID_LOG_INFO, "midv", "%s: %s", what, text);
#endif
	std::fprintf(stderr, "%s: %s\n", what, text);
}

const char *const kVert = R"GLSL(
layout(location = 0) in vec3 a_p;      // x y z
layout(location = 1) in vec4 a_t;      // u/z v/z 1/z light/z
layout(location = 2) in uvec4 a_m;     // a b c solid (Zeus2Gles::Vert)
layout(location = 3) in uint a_zmin;
// (every corner has w = 1: the values are interpolated linearly across the screen, as the board does)
layout(location = 0) out vec4 v_t;
layout(location = 1) out float v_z;
layout(location = 2) flat out uvec4 f_m;
layout(location = 3) flat out uint f_zmin;
void main()
{
	v_t = a_t;
	v_z = a_p.z;
	f_m = a_m;
	f_zmin = a_zmin;
#ifdef SHADER_DEPTH
	float z = 0.0;
#else
	float z = a_p.z / 8388608.0 - 1.0;
#endif
	gl_Position = vec4(a_p.x / 256.0 - 1.0, a_p.y / 200.0 - 1.0, z, 1.0);
}
)GLSL";

const char *const kFrag = R"GLSL(
precision highp float;
precision highp int;
precision highp usampler2D;
precision mediump sampler2D;
layout(location = 0) in vec4 v_t;
layout(location = 1) in float v_z;
layout(location = 2) flat in uvec4 f_m;
layout(location = 3) flat in uint f_zmin;
layout(binding = 0) uniform usampler2D u_wave;   // waveram 0, a byte a texel, 4096 x 4096
layout(binding = 1) uniform sampler2D u_pal;     // the picture's palettes, a row each, B G R
layout(location = 0) out vec4 o_color;           // blended ONE, SRC_ALPHA: the alpha is the destination's factor

uint wbyte(uint a) { return texelFetch(u_wave, ivec2(int(a & 4095u), int((a >> 12) & 4095u)), 0).r; }
// zeus2.h's texel accessors: x, y texels, base the texture's first byte, width in texels
uint texel(uint fmt, uint base, uint y, uint x, uint width)
{
	if (fmt == 1u) return wbyte(base + (y >> 1) * (width << 1) + ((x >> 2) << 3) + ((y & 1u) << 2) + (x & 3u));
	if (fmt == 0u) return (wbyte(base + (y >> 2) * (width << 2) + ((x >> 2) << 3) + ((y & 3u) << 1) + ((x >> 1) & 1u)) >> ((x & 1u) << 2)) & 15u;
	if (fmt == 2u) return wbyte(base + (((y >> 1) * (width << 1) + ((x >> 1) << 2) + ((y & 1u) << 1) + (x & 1u)) << 1));
	return wbyte(base + (y >> 2) * (width << 2) + ((x >> 1) << 3) + ((y & 3u) << 1) + (x & 1u));
}
uint alpha8(uint base, uint y, uint x, uint width)
{
	return wbyte(base + (((y >> 1) * (width << 1) + ((x >> 1) << 2) + ((y & 1u) << 1) + (x & 1u)) << 1) + 1u);
}
vec3 pal(uint i) { return texelFetch(u_pal, ivec2(int(i), int(f_m.y >> 21)), 0).bgr; }

void main()
{
	uint flags = f_m.x >> 28, fmt = (f_m.x >> 24) & 15u, width = f_m.y & 0xfffu, trans = (f_m.y >> 12) & 0x1ffu;
#ifdef SHADER_DEPTH
	int cur = int(v_z);
	if ((flags & 4u) != 0u) cur = 0xffffff;
	else if ((flags & 8u) != 0u) cur = max(cur, int(f_zmin));
	gl_FragDepth = float(clamp(cur, 0, 0xffffff)) / 16777216.0;
#endif
	float sa = float(f_m.z & 0x1ffu) / 256.0, da = float((f_m.z >> 9) & 0x1ffu) / 256.0;
	vec3 col;
	if ((flags & 1u) != 0u)
		col = vec3(float((f_m.w >> 16) & 255u), float((f_m.w >> 8) & 255u), float(f_m.w & 255u)) / 255.0;
	else
	{
		float z = 1.0 / v_t.z;
		int curu = int(v_t.x * z), curv = int(v_t.y * z);
		uint u0 = uint(max(curu >> 8, 0)), v0 = uint(max(curv >> 8, 0)), u1 = u0 + 1u, v1 = v0 + 1u;
		float uf = float(curu & 255) / 256.0, vf = float(curv & 255) / 256.0;
		uint base = (f_m.x & 0x3fffffu) << 2;
		if (fmt == 3u)
		{
			// direct colour: the texel as it is, written over (no blend)
			uint at = base + (((v0 >> 1) * (width << 1) + ((u0 >> 1) << 2) + ((v0 & 1u) << 1) + (u0 & 1u)) << 1);
			uint c = wbyte(at) | (wbyte(at + 1u) << 8);
			o_color = vec4(vec3(float((c >> 10) & 31u), float((c >> 5) & 31u), float(c & 31u)) * (8.0 / 255.0), 0.0);
			return;
		}
		uint t0 = texel(fmt, base, v0, u0, width), t1 = texel(fmt, base, v0, u1, width);
		uint t2 = texel(fmt, base, v1, u0, width), t3 = texel(fmt, base, v1, u1, width);
		vec4 w = vec4((1.0 - uf) * (1.0 - vf), uf * (1.0 - vf), (1.0 - uf) * vf, uf * vf);
		if (fmt == 2u)
		{
			// embedded alpha: filtered colour over the picture by the filtered alpha
			vec4 al = vec4(float(alpha8(base, v0, u0, width)), float(alpha8(base, v0, u1, width)),
			               float(alpha8(base, v1, u0, width)), float(alpha8(base, v1, u1, width)));
			float a = floor(dot(w, al) + 0.001) / 256.0;
			if (a <= 0.0) discard;
			o_color = vec4((pal(t0) * w.x + pal(t1) * w.y + pal(t2) * w.z + pal(t3) * w.w) * a, 1.0 - a);
			return;
		}
		// at a transparent edge: drawn when the texel under the sample is opaque or the opaque texels weigh 0.4, in their
		// colour (zeus2.cpp)
		vec4 o = vec4(notEqual(uvec4(t0, t1, t2, t3), uvec4(trans)));
		float cover = dot(w, o);
		if (t0 == trans && cover < 0.4) discard;
		w *= o / cover;
		col = pal(t0) * w.x + pal(t1) * w.y + pal(t2) * w.z + pal(t3) * w.w;
		col = min(col * clamp(v_t.w * z, 0.0, 4.0), vec3(1.0));
	}
	if ((flags & 2u) != 0u)
	{
		if (sa <= 0.0) discard;
		o_color = vec4(col * min(sa, 1.0), min(da, 1.0));
	}
	else
		o_color = vec4(col, 0.0);
}
)GLSL";

const char *const kShowVert = R"GLSL(
uniform vec4 u_rect;   // the corners on the target, -1..1
uniform vec4 u_uv;
layout(location = 0) out vec2 v_uv;
void main()
{
	vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
	v_uv = mix(u_uv.xy, u_uv.zw, p);
	gl_Position = vec4(mix(u_rect.xy, u_rect.zw, p), 0.0, 1.0);
}
)GLSL";
const char *const kShowFrag = R"GLSL(
precision mediump float;
layout(binding = 0) uniform sampler2D u_tex;
layout(location = 0) in highp vec2 v_uv;
layout(location = 0) out vec4 o_color;
void main()
{
	o_color = vec4(texture(u_tex, v_uv).rgb, 1.0);
}
)GLSL";

GLuint build(const char *defines, const char *vs, const char *fs)
{
	const GLuint p = glCreateProgram();
	const char *src[2] = {vs, fs};
	for (int k = 0; k < 2; k++)
	{
		const std::string text = std::string("#version 320 es\n") + defines + src[k];
		const char *c = text.c_str();
		const GLuint s = glCreateShader(k ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
		glShaderSource(s, 1, &c, nullptr);
		glCompileShader(s);
		GLint done = 0;
		glGetShaderiv(s, GL_COMPILE_STATUS, &done);
		if (!done) { char log[2048] = {}; glGetShaderInfoLog(s, sizeof log, nullptr, log); say("Zeus shader", log); return 0; }
		glAttachShader(p, s);
		glDeleteShader(s);
	}
	glLinkProgram(p);
	GLint done = 0;
	glGetProgramiv(p, GL_LINK_STATUS, &done);
	if (!done) { char log[2048] = {}; glGetProgramInfoLog(p, sizeof log, nullptr, log); say("Zeus program", log); return 0; }
	return p;
}

GLuint texture(GLenum format, int w, int h, GLint filter)
{
	GLuint t = 0;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_2D, t);
	glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	return t;
}

} // namespace

bool Zeus2Gles::init()
{
	if (m_tried) return m_ok;
	m_tried = true;
	say("OpenGL ES", reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
	m_prog[0] = build("", kVert, kFrag);
	m_prog[1] = build("#define SHADER_DEPTH\n", kVert, kFrag);
	m_prog_show = build("", kShowVert, kShowFrag);
	if (!m_prog[0] || !m_prog[1] || !m_prog_show) return false;
	m_u_rect = glGetUniformLocation(m_prog_show, "u_rect");
	m_u_uv = glGetUniformLocation(m_prog_show, "u_uv");
	glActiveTexture(GL_TEXTURE0);
	m_tex_wave = texture(GL_R8UI, 4096, 4096, GL_NEAREST);
	for (unsigned &t : m_tex_pal) t = texture(GL_RGBA8, 256, kPalRows, GL_NEAREST);
	m_tex_blit = texture(GL_RGBA8, kW, kH, GL_NEAREST);
	glBindTexture(GL_TEXTURE_2D, m_tex_blit);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);   // (0x00RRGGBB words)
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
	glGenFramebuffers(kPages, m_fbo);
	for (int p = 0; p < kPages; p++)
	{
		m_color[p] = texture(GL_RGBA8, kW * m_scale, kH * m_scale, GL_LINEAR);
		m_depth[p] = texture(GL_DEPTH_COMPONENT24, kW * m_scale, kH * m_scale, GL_NEAREST);
		glBindFramebuffer(GL_FRAMEBUFFER, m_fbo[p]);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_color[p], 0);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, m_depth[p], 0);
		if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { say("Zeus", "no framebuffer"); return false; }
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	}
	glGenVertexArrays(1, &m_vao_none);
	glGenVertexArrays(1, &m_vao);
	glGenBuffers(1, &m_vbo);
	glGenBuffers(1, &m_ibo);
	glBindVertexArray(m_vao);
	glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_ibo);
	auto at = [](size_t o) { return reinterpret_cast<const void *>(o); };
	for (int i = 0; i < 4; i++) glEnableVertexAttribArray(GLuint(i));
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vert), at(offsetof(Vert, x)));
	glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(Vert), at(offsetof(Vert, upz)));
	glVertexAttribIPointer(2, 4, GL_UNSIGNED_INT, sizeof(Vert), at(offsetof(Vert, a)));
	glVertexAttribIPointer(3, 1, GL_UNSIGNED_INT, sizeof(Vert), at(offsetof(Vert, zmin)));
	glBindVertexArray(0);
	m_ok = true;
	return true;
}

void Zeus2Gles::poly(zeus2_device &z, const zeus2_poly_extra_data &e, const zeus2_gpu_vertex *v, int n)
{
	if (n < 3) return;
	m_wave = z.waveram0();
	const uint32_t col0 = e.frame_base & ((1u << e.frame_shift) - 1);
	uint32_t local = 0;
	Cmd c{};
	c.kind = Cmd::Draw;
	c.page = page_of(e.frame_base >> e.frame_shift, local);
	const zeus2c::rectangle &clip = z.zeus_cliprect;
	c.x0 = std::max(0, int(col0) + clip.min_x);
	c.x1 = std::min(int(col0) + clip.max_x, kW - 1);
	c.y0 = std::max(0, int(local) + clip.min_y);
	c.y1 = std::min(int(local) + clip.max_y, kH - 1);
	if (c.x1 < c.x0 || c.y1 < c.y0) return;
	c.depth_test = e.depth_test_enable;
	c.depth_write = e.depth_write_enable && e.fmt != 3;   // (direct colour writes the colour only)
	c.shader_depth = (c.depth_test || c.depth_write) && (e.depth_clear_enable || e.depth_min_enable);
	for (int i = 0; i < n && !c.shader_depth; i++) c.shader_depth = !(v[i].p[0] >= 0.0f && v[i].p[0] <= 16777215.0f);

	if (!m_pal_have || z.m_pal_version != m_pal_version)
	{
		m_pals.insert(m_pals.end(), z.m_pal_table, z.m_pal_table + 256);
		m_pal_version = z.m_pal_version;
		m_pal_have = true;
	}
	const uint32_t texbase = uint32_t(e.texbase - z.waveram0()) & 0x3fffff;
	if (m_dirty_hi > m_dirty_lo && !e.solid_enable)
	{
		// (the rows the polygon's texture reaches: has the game written there since they went to the GPU?)
		const uint32_t r0 = texbase / kWaveRow;
		if (r0 < m_dirty_hi)
		{
			float last = 0.0f;
			for (int i = 0; i < n; i++) if (v[i].p[3] > 0.0f) last = std::max(last, v[i].p[2] / v[i].p[3]);
			const uint32_t bytes = (uint32_t(std::min(last, 1e6f)) / 256 + 5) * std::max<uint32_t>(e.texwidth, 1) * (e.fmt == 2 || e.fmt == 3 ? 2 : 1);
			const uint32_t r1 = std::min((texbase + bytes / 4) / kWaveRow, kWaveRows - 1);
			for (uint32_t r = std::max(r0, m_dirty_lo); r <= r1 && r < m_dirty_hi; r++)
				if (m_wave_dirty[r]) { m_wave_need[r] = 1; m_wave_any_need = true; }
		}
	}

	const uint32_t first = uint32_t(m_verts.size());
	Vert *out = m_verts.grow(size_t(n));
	Vert q;
	q.a = texbase | uint32_t(e.fmt) << 24 | ((e.solid_enable ? 1u : 0u) | (e.blend_enable ? 2u : 0u) | (e.depth_clear_enable ? 4u : 0u) | (e.depth_min_enable ? 8u : 0u)) << 28;
	q.b = uint32_t(e.texwidth & 0xfff) | uint32_t(e.transcolor & 0x1ff) << 12 | uint32_t(m_pals.size() / 256 - 1) << 21;
	q.c = std::min<uint32_t>(e.srcAlpha & 0xffff, 0x1ff) | std::min<uint32_t>(e.dstAlpha & 0xffff, 0x1ff) << 9;
	const uint32_t sc = e.solidcolor;
	q.solid = ((sc & 0x7c00) << 9) | ((sc & 0x3e0) << 6) | ((sc & 0x1f) << 3);
	q.zmin = uint32_t(std::max(e.zbuf_min, 0));
	for (int i = 0; i < n; i++)
	{
		Vert &o = out[i];
		o.x = v[i].x + float(col0);
		o.y = v[i].y + float(local);
		o.z = v[i].p[0]; o.upz = v[i].p[1]; o.vpz = v[i].p[2]; o.ooz = v[i].p[3]; o.lpz = v[i].p[4];
		o.a = q.a; o.b = q.b; o.c = q.c; o.solid = q.solid; o.zmin = q.zmin;
	}
	if (m_cmds.empty() || m_cmds.back().kind != Cmd::Draw || m_cmds.back().page != c.page || m_cmds.back().depth_test != c.depth_test ||
	    m_cmds.back().depth_write != c.depth_write || m_cmds.back().shader_depth != c.shader_depth || m_cmds.back().x0 != c.x0 ||
	    m_cmds.back().x1 != c.x1 || m_cmds.back().y0 != c.y0 || m_cmds.back().y1 != c.y1)
	{
		c.first = uint32_t(m_idx.size());
		m_cmds.push_back(c);
	}
	uint32_t *ix = m_idx.grow(size_t(n - 2) * 3);
	for (int i = 2; i < n; i++, ix += 3) { ix[0] = first; ix[1] = first + uint32_t(i) - 1; ix[2] = first + uint32_t(i); }
	m_cmds.back().count = uint32_t(m_idx.size()) - m_cmds.back().first;
	stats.polygons++;
	// (more palettes than a texture has rows: what there is, now)
	if (m_pals.size() / 256 >= size_t(kPalRows) && m_ok) execute();
}

void Zeus2Gles::clear(zeus2_device &z, uint32_t addr, uint32_t pixels, uint32_t rgb, int32_t depth)
{
	const uint32_t rowlen = 1u << z.frame_row_shift(), row = z.frame_row_of(addr);
	const uint32_t rows = std::min<uint32_t>((pixels + (addr & (rowlen - 1)) + rowlen - 1) / rowlen, 2048);
	if (m_host_any) for (uint32_t r = row; r < row + rows; r++) m_host_rows[r & 2047] = false;
	for (uint32_t r = row, left = rows; left && r < uint32_t(kH * kPages);)
	{
		Cmd c{};
		c.kind = Cmd::Clear;
		uint32_t local = 0;
		c.page = page_of(r, local);
		const uint32_t n = std::min(left, uint32_t(kH) - local);
		c.y0 = int(local); c.y1 = int(local + n) - 1;
		c.rgb = rgb; c.depth = depth;
		// (the game clears in stripes: one clear for those that lie together)
		if (!m_cmds.empty() && m_cmds.back().kind == Cmd::Clear && m_cmds.back().page == c.page && m_cmds.back().rgb == rgb &&
		    m_cmds.back().depth == depth && m_cmds.back().y1 + 1 == c.y0)
			m_cmds.back().y1 = c.y1;
		else
			m_cmds.push_back(c);
		r += n; left -= n;
	}
}

void Zeus2Gles::waveram_write(uint32_t word)
{
	const uint32_t r = (word / kWaveRow) & (kWaveRows - 1);
	m_wave_dirty[r] = 1;
	if (m_dirty_hi <= m_dirty_lo) { m_dirty_lo = r; m_dirty_hi = r + 1; }
	else { m_dirty_lo = std::min(m_dirty_lo, r); m_dirty_hi = std::max(m_dirty_hi, r + 1); }
	// (a polygon of this picture reads the old contents: rare - what there is, now)
	if (m_wave_need[r] && m_ok) execute();
}

void Zeus2Gles::upload_wave()
{
	if (!m_wave_any_need) return;
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, m_tex_wave);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	for (uint32_t r = m_dirty_lo; r < m_dirty_hi;)
	{
		if (!m_wave_need[r]) { r++; continue; }
		// (what has changed nearby goes along)
		uint32_t e = r + 1;
		while (e < m_dirty_hi && m_wave_dirty[e]) e++;
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, GLint(r), 4096, GLsizei(e - r), GL_RED_INTEGER, GL_UNSIGNED_BYTE, m_wave + size_t(r) * kWaveRow);
		std::fill(m_wave_dirty.begin() + r, m_wave_dirty.begin() + e, uint8_t(0));
		std::fill(m_wave_need.begin() + r, m_wave_need.begin() + e, uint8_t(0));
		stats.wave_rows += e - r;
		r = e;
	}
	m_wave_any_need = false;
	while (m_dirty_lo < m_dirty_hi && !m_wave_dirty[m_dirty_lo]) m_dirty_lo++;
	while (m_dirty_hi > m_dirty_lo && !m_wave_dirty[m_dirty_hi - 1]) m_dirty_hi--;
}

void Zeus2Gles::execute()
{
	if (!m_cmds.empty())
	{
		upload_wave();
		if (!m_verts.empty())
		{
			m_pal_tex = (m_pal_tex + 1) % kPalTex;   // (one the GPU is done with)
			glActiveTexture(GL_TEXTURE1);
			glBindTexture(GL_TEXTURE_2D, m_tex_pal[m_pal_tex]);
			glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
			glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, GLsizei(std::min<size_t>(m_pals.size() / 256, kPalRows)), GL_RGBA, GL_UNSIGNED_BYTE, m_pals.data());
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, m_tex_wave);
			glBindVertexArray(m_vao);
			glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
			glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(m_verts.size() * sizeof(Vert)), m_verts.data(), GL_STREAM_DRAW);
			glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(m_idx.size() * 4), m_idx.data(), GL_STREAM_DRAW);
		}
		glEnable(GL_SCISSOR_TEST);
		glEnable(GL_BLEND);
		glBlendFunc(GL_ONE, GL_SRC_ALPHA);
		glEnable(GL_DEPTH_TEST);
		glViewport(0, 0, kW * m_scale, kH * m_scale);
		int page = -1, prog = -1;
		const int s = m_scale;
		for (const Cmd &c : m_cmds)
		{
			if (c.page != page) { page = c.page; glBindFramebuffer(GL_FRAMEBUFFER, m_fbo[page]); }
			if (c.kind == Cmd::Clear)
			{
				if (c.y0 == 0 && c.y1 >= kH - 1) glDisable(GL_SCISSOR_TEST);   // (all of it: nothing to be loaded into the tiles)
				else glScissor(0, c.y0 * s, kW * s, (c.y1 - c.y0 + 1) * s);
				glDepthMask(GL_TRUE);
				glClearColor(float((c.rgb >> 16) & 255) / 255.0f, float((c.rgb >> 8) & 255) / 255.0f, float(c.rgb & 255) / 255.0f, 1.0f);
				glClearDepthf(float(std::clamp(c.depth, 0, 0xffffff)) / 16777216.0f);
				glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
				glEnable(GL_SCISSOR_TEST);
				continue;
			}
			if (int(c.shader_depth) != prog) { prog = c.shader_depth; glUseProgram(m_prog[prog]); }
			glScissor(c.x0 * s, c.y0 * s, (c.x1 - c.x0 + 1) * s, (c.y1 - c.y0 + 1) * s);
			glDepthFunc(c.depth_test ? GL_LEQUAL : GL_ALWAYS);
			glDepthMask(c.depth_write ? GL_TRUE : GL_FALSE);
			glDrawElements(GL_TRIANGLES, GLsizei(c.count), GL_UNSIGNED_INT, reinterpret_cast<const void *>(size_t(c.first) * 4));
			stats.draws++;
		}
		glBindVertexArray(0);
		glDepthMask(GL_TRUE);
		glDisable(GL_BLEND);
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_SCISSOR_TEST);
		stats.verts += m_verts.size();
		stats.palettes += m_pals.size() / 256;
	}
	m_cmds.clear();
	m_verts.clear();
	m_idx.clear();
	m_pals.clear();
	m_pal_have = false;
}

// All that was given to the GPU so far ends with a fence; the one m_behind pictures ago has to be reached
bool Zeus2Gles::wait_turn()
{
	GLsync now = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	GLsync old = static_cast<GLsync>(m_fence[m_fence_at]);
	m_fence[m_fence_at] = now;
	m_fence_at = (m_fence_at + 1) % m_behind;
	if (!old) { glFlush(); return true; }
	const double t0 = os::seconds();
	const GLenum r = glClientWaitSync(old, GL_SYNC_FLUSH_COMMANDS_BIT, 2000000000ull);
	fence_waited += os::seconds() - t0;
	glDeleteSync(old);
	if (r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED) return true;
	say("Zeus", "the GPU does not answer: no more pictures");
	return false;
}

void Zeus2Gles::frame_end(zeus2_device &z, const uint32_t *rgb, int stride, int vis_w, int vis_h)
{
	if (init() && !wait_turn()) m_ok = false;
	if (!m_ok) { m_cmds.clear(); m_verts.clear(); m_idx.clear(); m_pals.clear(); m_pal_have = false; return; }
	execute();
	stats.pictures++;
	uint32_t local = 0;
	const uint32_t row = z.frame_addr_from_xy(0, 0, false) >> z.frame_row_shift();
	m_shown = page_of(row, local);
	bool host = false;
	if (m_host_any)
	{
		m_host_any = std::find(m_host_rows.begin(), m_host_rows.end(), true) != m_host_rows.end();
		for (int y = 0; y < vis_h && !host; y++) host = m_host_rows[(row + uint32_t(y)) & 2047];
	}
	if (host)
	{
		const int w = std::min(vis_w, kW), h = std::min(vis_h, kH);
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, m_tex_blit);
		glPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgb);
		glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
		glBindFramebuffer(GL_FRAMEBUFFER, m_fbo[m_shown]);
		glViewport(0, 0, w * m_scale, h * m_scale);
		glUseProgram(m_prog_show);
		glUniform4f(m_u_rect, -1, -1, 1, 1);
		glUniform4f(m_u_uv, 0, 0, float(w) / kW, float(h) / kH);
		glBindVertexArray(m_vao_none);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glBindVertexArray(0);
	}
}

void Zeus2Gles::present(int x, int y, int w, int h)
{
	if (!m_ok) return;
	glViewport(x, y, w, h);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, m_color[m_shown]);
	glUseProgram(m_prog_show);
	glUniform4f(m_u_rect, -1, -1, 1, 1);
	glUniform4f(m_u_uv, 0, 1, 1, 0);
	glBindVertexArray(m_vao_none);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glBindVertexArray(0);
}

bool Zeus2Gles::read(std::vector<uint32_t> &rgb, int &w, int &h)
{
	if (!m_ok) return false;
	w = kW * m_scale; h = kH * m_scale;
	rgb.resize(size_t(w) * size_t(h));
	glBindFramebuffer(GL_FRAMEBUFFER, m_fbo[m_shown]);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgb.data());
	for (uint32_t &p : rgb) p = (p & 0xff) << 16 | (p & 0xff00) | ((p >> 16) & 0xff);
	return true;
}
