// What MAME's 3dfx Voodoo device (src/devices/video/voodoo*.{h,cpp}, BSD-3-Clause, copyright-holders: Aaron Giles) takes
// from MAME's framework, written out for the port so that the device's own files keep MAME's text:
//  - the basic types and bit helpers of src/lib/util/coretmpl.h, the palette helpers and rgb_t of src/lib/util/palette.h,
//  - a device_t / running_machine / screen_device / devcb stand-in on top of the project's scheduler port (emu/mame_sched.h),
//  - the parts of poly_manager (src/devices/video/poly.h, BSD-3-Clause, copyright-holders: Ville Linde, Aaron Giles) the
//    Voodoo uses: render_triangle and render_tile with the same extents, and the poly_array slots.
// The rasterizer draws at once, on the calling thread (MAME's single-threaded path renders each unit as it is queued);
// MAME waits for its threads before anything that would change what a queued polygon reads, so a pixel ends up the same.
// Everything lives in namespace mvd, so that none of MAME's short names reach the rest of the project.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <list>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "emu/mame_sched.h"

// MAME's macros (src/emu/emucore.h, osdcomm.h, devfind.h); only the Voodoo's own sources include this header
#define NAME(x) x, #x
#define FUNC(x) &x, #x
#define ATTR_COLD
#if defined(_MSC_VER)
#define ATTR_FORCE_INLINE __forceinline
#else
#define ATTR_FORCE_INLINE inline __attribute__((always_inline))
#endif
#define EXPECTED(x) (x)
#define UNEXPECTED(x) (x)
#define ALLOW_SAVE_TYPE(x)
#define DECLARE_DEVICE_TYPE(Type, Class) inline constexpr ::mvd::device_type Type = 1;
#define DEFINE_DEVICE_TYPE(Type, Class, ShortName, FullName)
#define ACCESSING_BITS_0_15 ((mem_mask & 0x0000ffffU) != 0)
#define ACCESSING_BITS_16_31 ((mem_mask & 0xffff0000U) != 0)
#define BYTE4_XOR_LE(a) (a)
#define BYTE_XOR_LE(a) (a)
#define COMBINE_DATA(varptr) (*(varptr) = (*(varptr) & ~mem_mask) | (data & mem_mask))

namespace mvd {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s8 = int8_t;
using s16 = int16_t;
using s32 = int32_t;
using s64 = int64_t;
using offs_t = u32;
using device_type = int;

using attoseconds_t = msched::attoseconds_t;
using attotime = msched::attotime;
using emu_timer = msched::timer;
constexpr attoseconds_t ATTOSECONDS_PER_SECOND = msched::ATTOSECONDS_PER_SECOND;

// attotime::as_string / as_hz (msched's attotime has neither)
inline const char *attotime_string(const attotime &t, int precision = 9)
{
	static thread_local char buffer[4][64];
	static thread_local int index;
	char *dest = buffer[index++ % 4];
	if (t.is_never())
		return std::strcpy(dest, "(never)");
	attoseconds_t frac = t.attoseconds();
	for (int i = precision; i < 18; i++)
		frac /= 10;
	std::snprintf(dest, 64, "%d.%0*lld", t.seconds(), precision, (long long)frac);
	return dest;
}
inline double attotime_hz(const attotime &t)
{
	if (t.is_never() || t.is_zero())
		return 0.0;
	return (t.seconds() == 0) ? double(ATTOSECONDS_PER_SECOND) / double(t.attoseconds()) : 1.0 / t.as_double();
}

// coretmpl.h
template <typename T, typename U> constexpr T make_bitmask(U n)
{
	return T((n < (8 * sizeof(T)) ? (std::make_unsigned_t<T>(1) << n) : std::make_unsigned_t<T>(0)) - 1);
}
template <typename T, typename U> constexpr T BIT(T x, U n) noexcept { return (x >> n) & T(1); }
template <typename T, typename U, typename V> constexpr T BIT(T x, U n, V w) { return (x >> n) & make_bitmask<T>(w); }
namespace util {
template <typename T, typename U> constexpr std::make_signed_t<T> sext(T value, U width) noexcept
{
	return std::make_signed_t<T>(value << (8 * sizeof(value) - width)) >> (8 * sizeof(value) - width);
}
}
constexpr u32 swapendian_int32(u32 val) noexcept { return (val << 24) | ((val << 8) & 0x00ff0000) | ((val >> 8) & 0x0000ff00) | (val >> 24); }

// printf-style formatting as MAME's string_format / logerror take it (std::string arguments become C strings)
template <typename T> inline decltype(auto) fmt_arg(T &&v)
{
	if constexpr (std::is_same_v<std::decay_t<T>, std::string>)
		return v.c_str();
	else
		return std::forward<T>(v);
}
template <typename... Args> std::string string_format(const char *fmt, Args &&...args)
{
	char buffer[2048];
	std::snprintf(buffer, sizeof(buffer), fmt, fmt_arg(std::forward<Args>(args))...);
	return buffer;
}
template <typename... Args> [[noreturn]] void fatalerror(const char *fmt, Args &&...args)
{
	throw std::runtime_error(string_format(fmt, std::forward<Args>(args)...));
}
template <typename... Args> void osd_printf_info(const char *, Args &&...) {}
template <typename... Args> void popmessage(Args &&...) {}

// the profiler: not kept
enum { PROFILER_USER2 = 0 };
struct profiler_scope { void stop() {} };
struct profiler_stub { profiler_scope start(int) { return {}; } };
inline profiler_stub g_profiler;

// debug keys: never pressed
enum { KEYCODE_L, KEYCODE_BACKSLASH, KEYCODE_ENTER };
struct input_stub { bool code_pressed(int) const { return false; } };

// palette.h
class rgb_t
{
public:
	constexpr rgb_t() : m_data(0) { }
	constexpr rgb_t(uint32_t data) : m_data(data) { }
	constexpr rgb_t(uint8_t r, uint8_t g, uint8_t b) : m_data((255 << 24) | (r << 16) | (g << 8) | b) { }
	constexpr rgb_t(uint8_t a, uint8_t r, uint8_t g, uint8_t b) : m_data((uint32_t(a) << 24) | (r << 16) | (g << 8) | b) { }
	constexpr uint8_t a() const { return m_data >> 24; }
	constexpr uint8_t r() const { return m_data >> 16; }
	constexpr uint8_t g() const { return m_data >> 8; }
	constexpr uint8_t b() const { return m_data >> 0; }
	rgb_t &set_a(uint8_t a) { m_data &= ~0xff000000; m_data |= uint32_t(a) << 24; return *this; }
	rgb_t &set_r(uint8_t r) { m_data &= ~0x00ff0000; m_data |= r << 16; return *this; }
	rgb_t &set_g(uint8_t g) { m_data &= ~0x0000ff00; m_data |= g <<  8; return *this; }
	rgb_t &set_b(uint8_t b) { m_data &= ~0x000000ff; m_data |= b <<  0; return *this; }
	constexpr operator uint32_t() const { return m_data; }
	rgb_t &scale8(uint8_t scale) { m_data = rgb_t(clamphi((a() * scale) >> 8), clamphi((r() * scale) >> 8), clamphi((g() * scale) >> 8), clamphi((b() * scale) >> 8)); return *this; }
	rgb_t &operator=(uint32_t rhs) { m_data = rhs; return *this; }
	rgb_t &operator+=(const rgb_t &rhs) { m_data = uint32_t(*this + rhs); return *this; }
	rgb_t &operator-=(const rgb_t &rhs) { m_data = uint32_t(*this - rhs); return *this; }
	constexpr rgb_t operator+(const rgb_t &rhs) const { return rgb_t(clamphi(a() + rhs.a()), clamphi(r() + rhs.r()), clamphi(g() + rhs.g()), clamphi(b() + rhs.b())); }
	constexpr rgb_t operator-(const rgb_t &rhs) const { return rgb_t(clamplo(a() - rhs.a()), clamplo(r() - rhs.r()), clamplo(g() - rhs.g()), clamplo(b() - rhs.b())); }
	static constexpr uint8_t clamp(int32_t value) { return (value < 0) ? 0 : (value > 255) ? 255 : value; }
	static constexpr uint8_t clamphi(int32_t value) { return (value > 255) ? 255 : value; }
	static constexpr uint8_t clamplo(int32_t value) { return (value < 0) ? 0 : value; }
private:
	uint32_t m_data;
};

template <int NumBits>
constexpr uint8_t palexpand(uint8_t bits)
{
	if (NumBits == 1) { return (bits & 0x01) ? 0xff : 0x00; }
	if (NumBits == 2) { bits &= 0x03; return (bits << 6) | (bits << 4) | (bits << 2) | bits; }
	if (NumBits == 3) { bits &= 0x07; return (bits << 5) | (bits << 2) | (bits >> 1); }
	if (NumBits == 4) { bits &= 0x0f; return (bits << 4) | bits; }
	if (NumBits == 5) { bits &= 0x1f; return (bits << 3) | (bits >> 2); }
	if (NumBits == 6) { bits &= 0x3f; return (bits << 2) | (bits >> 4); }
	if (NumBits == 7) { bits &= 0x7f; return (bits << 1) | (bits >> 6); }
	return bits;
}
constexpr uint8_t pal5bit(uint8_t bits) { return palexpand<5>(bits); }
constexpr uint8_t pal6bit(uint8_t bits) { return palexpand<6>(bits); }
template <int RBits, int GBits, int BBits>
constexpr rgb_t rgbexpand(uint32_t data, uint8_t rshift, uint8_t gshift, uint8_t bshift)
{
	return rgb_t(palexpand<RBits>(data >> rshift), palexpand<GBits>(data >> gshift), palexpand<BBits>(data >> bshift));
}
template <int ABits, int RBits, int GBits, int BBits>
constexpr rgb_t argbexpand(uint32_t data, uint8_t ashift, uint8_t rshift, uint8_t gshift, uint8_t bshift)
{
	return rgb_t(palexpand<ABits>(data >> ashift), palexpand<RBits>(data >> rshift), palexpand<GBits>(data >> gshift), palexpand<BBits>(data >> bshift));
}

// rectangle and a 32-bit bitmap
struct rectangle
{
	int min_x = 0, max_x = 0, min_y = 0, max_y = 0;
	constexpr rectangle() = default;
	constexpr rectangle(int minx, int maxx, int miny, int maxy) : min_x(minx), max_x(maxx), min_y(miny), max_y(maxy) {}
	constexpr int left() const { return min_x; }
	constexpr int right() const { return max_x; }
	constexpr int top() const { return min_y; }
	constexpr int bottom() const { return max_y; }
	constexpr int width() const { return max_x + 1 - min_x; }
	constexpr int height() const { return max_y + 1 - min_y; }
	void setx(int minx, int maxx) { min_x = minx; max_x = maxx; }
	void sety(int miny, int maxy) { min_y = miny; max_y = maxy; }
	bool operator==(const rectangle &r) const { return min_x == r.min_x && max_x == r.max_x && min_y == r.min_y && max_y == r.max_y; }
};

class bitmap_rgb32
{
public:
	void allocate(int width, int height) { m_width = width; m_height = height; m_pixels.assign(size_t(width) * size_t(height), 0); }
	int width() const { return m_width; }
	int height() const { return m_height; }
	u32 &pix(int y, int x = 0) { return m_pixels[size_t(y) * size_t(m_width) + size_t(x)]; }
	const u32 &pix(int y, int x = 0) const { return m_pixels[size_t(y) * size_t(m_width) + size_t(x)]; }
	void fill(u32 color, const rectangle &clip)
	{
		for (int y = std::max(clip.min_y, 0); y <= std::min(clip.max_y, m_height - 1); y++)
			for (int x = std::max(clip.min_x, 0); x <= std::min(clip.max_x, m_width - 1); x++)
				pix(y, x) = color;
	}
private:
	int m_width = 0, m_height = 0;
	std::vector<u32> m_pixels;
};

// delegate<R (Args...)> bound to a member function and its object (MAME's delegate, as the Voodoo builds them)
template <typename Signature> class delegate;
template <typename R, typename... Args>
class delegate<R (Args...)>
{
public:
	delegate() = default;
	template <class C>
	delegate(R (C::*mfp)(Args...), C *obj) : m_obj(obj)
	{
		static_assert(sizeof(mfp) <= sizeof(m_mfp));
		std::memcpy(m_mfp, &mfp, sizeof(mfp));
		m_thunk = [](void *o, const unsigned char *stored, Args... args) -> R
		{
			decltype(mfp) f;
			std::memcpy(&f, stored, sizeof(f));
			return (static_cast<C *>(o)->*f)(std::forward<Args>(args)...);
		};
	}
	R operator()(Args... args) const { return m_thunk(m_obj, m_mfp, std::forward<Args>(args)...); }
	bool isnull() const { return m_thunk == nullptr; }
private:
	void *m_obj = nullptr;
	alignas(8) unsigned char m_mfp[32] = {};
	R (*m_thunk)(void *, const unsigned char *, Args...) = nullptr;
};

// the machine: the scheduler, the CPU the device stalls, logging
constexpr u32 SUSPEND_REASON_TRIGGER = 0x0008;   // MAME's device_execute_interface value
class running_machine
{
public:
	msched::scheduler *sched = nullptr;
	msched::exec_device *cpu = nullptr;
	int cpu_trigger = 0;                          // the trigger the CPU spins for (0: none)
	std::function<void(const char *)> log;        // logerror text; nothing is formatted while unset

	attotime time() const { return worker ? worker_time : sched ? sched->time() : attotime::zero; }
	// (voodoo1_device::set_thread) the device runs on its own thread: the time is that of the write being worked off
	bool worker = false;
	attotime worker_time = attotime::zero;
	std::function<void()> settle;                 // called before a timer of the device or of its screen runs: the thread done and idle
	void settled() { if (settle) settle(); }
	const char *describe_context() const { return "voodoo"; }
	input_stub input() const { return {}; }

	struct scheduler_proxy
	{
		running_machine &m;
		// scheduler::trigger: resume a CPU spinning until this trigger
		void trigger(int trigid)
		{
			if (m.cpu && m.cpu_trigger == trigid)
			{
				m.cpu_trigger = 0;
				m.cpu->resume(SUSPEND_REASON_TRIGGER);
			}
		}
	};
	scheduler_proxy scheduler() { return { *this }; }
};

struct machine_config {};
struct finder_base { static constexpr const char *DUMMY_TAG = "dummy"; };

class device_t
{
public:
	device_t(const machine_config &, device_type type, const char *tag, device_t *owner, u32 clock)
		: m_machine(std::make_shared<running_machine>()), m_type(type), m_tag(tag ? tag : ""), m_clock(clock)
	{
		m_attoseconds_per_clock = clock ? msched::HZ_TO_ATTOSECONDS(clock) : 0;
		(void)owner;
	}
	virtual ~device_t() = default;

	// the device_t interface the Voodoo overrides
	virtual void device_start() {}
	virtual void device_stop() {}
	virtual void device_reset() {}
	virtual void device_post_load() {}

	running_machine &machine() const { return *m_machine; }
	device_type type() const { return m_type; }
	const char *tag() const { return m_tag.c_str(); }
	u32 clock() const { return m_clock; }

	// device_t::clocks_to_attotime
	attotime clocks_to_attotime(u64 numclocks) const noexcept
	{
		if (numclocks < m_clock)
			return attotime(0, attoseconds_t(numclocks) * m_attoseconds_per_clock);
		u32 const quotient = u32(numclocks / m_clock);
		u32 const remainder = u32(numclocks % m_clock);
		return attotime(quotient, attoseconds_t(u64(remainder) * u64(m_attoseconds_per_clock)));
	}

	template <class C> emu_timer *timer_alloc(void (C::*fn)(s32), const char *, C *obj)
	{
		return machine().sched->timer_alloc([obj, fn](int32_t param) { obj->machine().settled(); (obj->*fn)(param); });
	}

	template <typename... Args> void logerror(const char *fmt, Args &&...args) const
	{
		if (m_machine->log)
			m_machine->log(string_format(fmt, std::forward<Args>(args)...).c_str());
	}

	// save states: the port has none
	template <typename T> void save_item(T &&, const char *) {}
	template <typename T> void save_pointer(T &&, const char *, u32) {}

protected:
	std::shared_ptr<running_machine> m_machine;
	device_type m_type;
	std::string m_tag;
	u32 m_clock;
	attoseconds_t m_attoseconds_per_clock;
};

// the CPU as the device sees it (m_cpu->eat_cycles, spin_until_trigger)
class cpu_device
{
public:
	explicit cpu_device(running_machine &m) : m_machine(m) {}
	void eat_cycles(int cycles) { if (m_machine.cpu) m_machine.cpu->eat_cycles(cycles); }
	void spin_until_trigger(int trigid)
	{
		if (!m_machine.cpu)
			return;
		m_machine.cpu_trigger = trigid;
		m_machine.cpu->suspend(SUSPEND_REASON_TRIGGER, true);
	}
	offs_t pc() const { return 0; }
private:
	running_machine &m_machine;
};

template <class T> class required_device
{
public:
	required_device(device_t &owner, const char *) : m_obj(owner.machine()) {}
	template <typename U> void set_tag(U &&) {}
	T *operator->() { return &m_obj; }
private:
	T m_obj;
};

// devcb_write_line: a std::function; set it through vblank_callback().set(fn) and friends, as in MAME
class devcb_write_line
{
public:
	explicit devcb_write_line(device_t &) {}
	void operator()(int state) { if (m_fn) m_fn(state); }
	bool isunset() const { return !m_fn; }
	struct binder
	{
		devcb_write_line *cb;
		void set(std::function<void(int)> fn) { cb->m_fn = std::move(fn); }
	};
	binder bind() { return { this }; }
private:
	std::function<void(int)> m_fn;
};

// MAME's screen_device: the beam timing (vpos, time_until_pos), configure() from the video registers, the vblank and
// scanline-0 timers, and the partial updates into one RGB32 bitmap; a frame is complete at the start of VBLANK
// (MAME's video_manager::frame_update -> finish_screen_updates), when it is copied out for the owner
constexpr u32 UPDATE_HAS_NOT_CHANGED = 0x0001;
class screen_device
{
public:
	explicit screen_device(running_machine &m) : m_machine(m) {}

	// MAME's device_start with set_refresh_hz / set_size / set_visarea (a refresh rate without a VBLANK time)
	void start(int width, int height, const rectangle &visarea, attotime frame_period);

	void configure(int width, int height, const rectangle &visarea, attotime frame_period);
	int vpos() const;
	int hpos() const;
	attotime time_until_pos(int vpos, int hpos = 0) const;
	attotime time_until_vblank_start() const { return time_until_pos(m_visarea.bottom() + 1); }
	attotime time_until_vblank_end() const;
	bool vblank() const { return m_machine.time() < m_vblank_end_time; }
	attotime frame_period() const { return attotime(0, m_frame_period); }
	const rectangle &visible_area() const { return m_visarea; }
	int width() const { return m_width; }
	int height() const { return m_height; }
	u64 frame_number() const { return m_frame_number; }
	bool update_partial(int scanline);
	void reset_partial_updates();

	// the owner's view
	std::function<u32(bitmap_rgb32 &, const rectangle &)> update_fn;   // the device's screen update (MAME flags)
	std::function<void()> configure_cb;                                  // after configure()
	std::function<void()> frame_cb;                                      // after a frame was completed
	const bitmap_rgb32 &frame() const { return m_frame; }                // the last complete frame (the visible area)
	bool frame_valid() const { return m_frame_valid; }
	bool frame_changed() const { return m_frame_changed; }
	bool copy_frame = true;                                              // (false: complete_frame leaves the picture where it is)
	void complete_frame();                                               // finish_screen_updates + copy out

private:
	void vblank_begin(s32 param);
	void vblank_end(s32 param);
	void realloc_screen_bitmaps();

	running_machine &m_machine;
	int m_width = 640, m_height = 480, m_max_width = 0;
	rectangle m_visarea{ 0, 639, 0, 479 };
	attoseconds_t m_frame_period = 0, m_scantime = 1, m_pixeltime = 1, m_vblank_period = 0;
	attotime m_vblank_start_time, m_vblank_end_time, m_last_partial_reset;
	int m_last_partial_scan = 0;
	bool m_changed = true;
	u64 m_frame_number = 0;
	emu_timer *m_vblank_begin_timer = nullptr, *m_vblank_end_timer = nullptr, *m_scanline0_timer = nullptr;
	bitmap_rgb32 m_bitmap, m_frame;
	bool m_frame_valid = false, m_frame_changed = false;
};

class device_video_interface
{
public:
	device_video_interface(const machine_config &, device_t &device) : m_screen(device.machine()) {}
	screen_device &screen() { return m_screen; }
	const screen_device &screen() const { return m_screen; }
private:
	screen_device m_screen;
};

//**************************************************************************
//  poly_manager (poly.h), the parts the Voodoo uses
//**************************************************************************

static constexpr u8 POLY_FLAG_NO_WORK_QUEUE = 0x01;
static constexpr u8 POLY_FLAG_NO_CLIPPING = 0x02;
static constexpr int WORK_MAX_THREADS = 1;      // everything is drawn on the calling thread, as thread 0

class poly_array_base
{
public:
	virtual ~poly_array_base() = default;
	virtual void reset() {}
};

// poly_array: next(i) hands out a fresh item and remembers it as last(i). Items are drawn from at once, so one slot per
// tracking index is enough (MAME's array keeps older items alive only for work still queued on its threads). As in
// MAME's placement new, an item that is handed out again keeps the contents its default construction does not set.
template <class ArrayType, int TrackingCount>
class poly_array : public poly_array_base
{
public:
	static constexpr size_t CACHE_LINE_SIZE = 64;
	ArrayType &next(int tracking_index = 0)
	{
		ArrayType *item = &m_items[tracking_index];
		item->~ArrayType();
		new (item) ArrayType;
		return *item;
	}
	ArrayType &last(int tracking_index = 0) const { return m_items[tracking_index]; }
private:
	mutable std::array<ArrayType, (TrackingCount > 0) ? TrackingCount : 1> m_items{};
};

template <typename BaseType, class ObjectType, int MaxParams, u8 Flags = 0>
class poly_manager
{
public:
	struct vertex_t
	{
		vertex_t() { }
		vertex_t(BaseType _x, BaseType _y) { x = _x; y = _y; }
		BaseType x, y;
		std::array<BaseType, MaxParams> p;
	};

	struct extent_t
	{
		struct param_t
		{
			BaseType start;
			BaseType dpdx;
		};
		int16_t startx, stopx;
		std::array<param_t, MaxParams> param;
		void *userdata;
	};

	using render_delegate = delegate<void (int32_t, extent_t const &, ObjectType const &, int)>;

	using objectdata_array = poly_array<ObjectType, 1>;

	poly_manager(running_machine &) {}
	virtual ~poly_manager() = default;

	void wait(char const * = "general") {}
	objectdata_array &object_data() { return m_object; }
	void register_poly_array(poly_array_base &) {}

	static int32_t round_coordinate(BaseType value)
	{
		if (value >= BaseType(std::numeric_limits<int32_t>::max()))
			return std::numeric_limits<int32_t>::max();
		const BaseType ipart = std::floor(value);
		if (ipart < BaseType(std::numeric_limits<int32_t>::min()))
			return std::numeric_limits<int32_t>::min();
		const BaseType fpart = value - ipart;
		return int32_t(ipart) + ((fpart > BaseType(0.5)) ? 1 : 0);
	}

	// render_tile: as poly.h, each scanline's extent drawn at once
	template <int ParamCount>
	uint32_t render_tile(rectangle const &cliprect, const render_delegate &callback, vertex_t const &_v1, vertex_t const &_v2)
	{
		vertex_t const *v1 = &_v1;
		vertex_t const *v2 = &_v2;
		if (v2->y < v1->y)
			std::swap(v1, v2);
		int32_t v1y = round_coordinate(v1->y);
		int32_t v2y = round_coordinate(v2->y);
		int32_t v1yclip = v1y;
		int32_t v2yclip = v2y;
		if (!(Flags & POLY_FLAG_NO_CLIPPING))
		{
			v1yclip = std::max(v1yclip, cliprect.top());
			v2yclip = std::min(v2yclip, cliprect.bottom() + 1);
			if (v2yclip - v1yclip <= 0)
				return 0;
		}
		BaseType minx = v1->x;
		BaseType maxx = v2->x;
		if (minx > maxx)
			return 0;

		std::array<BaseType, ParamCount> param_dpdx;
		std::array<BaseType, ParamCount> param_dpdy;
		if (ParamCount > 0)
		{
			BaseType oox = BaseType(1.0) / (v2->x - v1->x);
			BaseType ooy = BaseType(1.0) / (v2->y - v1->y);
			for (int paramnum = 0; paramnum < ParamCount; paramnum++)
			{
				param_dpdx[paramnum] = oox * (v2->p[paramnum] - v1->p[paramnum]);
				param_dpdy[paramnum] = ooy * (v2->p[paramnum] - v1->p[paramnum]);
			}
		}

		int32_t istartx = round_coordinate(v1->x);
		int32_t istopx = round_coordinate(v2->x);
		if (istartx > istopx)
			std::swap(istartx, istopx);
		if (!(Flags & POLY_FLAG_NO_CLIPPING))
		{
			istartx = std::max(istartx, cliprect.left());
			istopx = std::min(istopx, cliprect.right() + 1);
			if (istartx >= istopx)
				return 0;
		}

		int32_t pixels = 0;
		extent_t extent;
		extent.userdata = nullptr;
		for (int32_t curscan = v1yclip; curscan < v2yclip; curscan++)
		{
			extent.startx = istartx;
			extent.stopx = istopx;
			pixels += istopx - istartx;
			if (ParamCount > 0)
			{
				BaseType fullstartx = BaseType(istartx) + BaseType(0.5);
				BaseType fully = BaseType(curscan) + BaseType(0.5);
				for (int paramnum = 0; paramnum < ParamCount; paramnum++)
				{
					extent.param[paramnum].start = v1->p[paramnum] + fullstartx * param_dpdx[paramnum] + fully * param_dpdy[paramnum];
					extent.param[paramnum].dpdx = param_dpdx[paramnum];
				}
			}
			if (draw_pixels) callback(curscan, extent, m_object.last(), 0);
		}
		return pixels;
	}

	// false: the extents are computed and counted (the pixels the chip's timing is reckoned from) but not drawn - the PC
	// version's GPU renderer draws the picture (voodoo1_device::set_software_raster)
	bool draw_pixels = true;

	// render_triangle: as poly.h, each scanline's extent drawn at once
	template <int ParamCount>
	uint32_t render_triangle(const rectangle &cliprect, const render_delegate &callback, const vertex_t &_v1, const vertex_t &_v2, const vertex_t &_v3)
	{
		vertex_t const *v1 = &_v1;
		vertex_t const *v2 = &_v2;
		vertex_t const *v3 = &_v3;
		if (v2->y < v1->y)
			std::swap(v1, v2);
		if (v3->y < v2->y)
		{
			std::swap(v2, v3);
			if (v2->y < v1->y)
				std::swap(v1, v2);
		}
		int32_t v1y = round_coordinate(v1->y);
		int32_t v3y = round_coordinate(v3->y);
		int32_t v1yclip = v1y;
		int32_t v3yclip = v3y;
		if (!(Flags & POLY_FLAG_NO_CLIPPING))
		{
			v1yclip = std::max(v1yclip, cliprect.top());
			v3yclip = std::min(v3yclip, cliprect.bottom() + 1);
			if (v3yclip - v1yclip <= 0)
				return 0;
		}

		BaseType dxdy_v1v2 = (v2->y == v1->y) ? BaseType(0.0) : (v2->x - v1->x) / (v2->y - v1->y);
		BaseType dxdy_v1v3 = (v3->y == v1->y) ? BaseType(0.0) : (v3->x - v1->x) / (v3->y - v1->y);
		BaseType dxdy_v2v3 = (v3->y == v2->y) ? BaseType(0.0) : (v3->x - v2->x) / (v3->y - v2->y);

		std::array<BaseType, ParamCount> param_start;
		std::array<BaseType, ParamCount> param_dpdx;
		std::array<BaseType, ParamCount> param_dpdy;
		if (ParamCount > 0)
		{
			BaseType a00 = v2->y - v3->y;
			BaseType a01 = v3->x - v2->x;
			BaseType a02 = v2->x*v3->y - v3->x*v2->y;
			BaseType a10 = v3->y - v1->y;
			BaseType a11 = v1->x - v3->x;
			BaseType a12 = v3->x*v1->y - v1->x*v3->y;
			BaseType a20 = v1->y - v2->y;
			BaseType a21 = v2->x - v1->x;
			BaseType a22 = v1->x*v2->y - v2->x*v1->y;
			BaseType det = a02 + a12 + a22;
			if (std::abs(det) < BaseType(0.00001))
			{
				for (int paramnum = 0; paramnum < ParamCount; paramnum++)
				{
					param_dpdx[paramnum] = BaseType(0.0);
					param_dpdy[paramnum] = BaseType(0.0);
					param_start[paramnum] = v1->p[paramnum];
				}
			}
			else
			{
				BaseType idet = BaseType(1.0) / det;
				for (int paramnum = 0; paramnum < ParamCount; paramnum++)
				{
					param_dpdx[paramnum]  = idet * (v1->p[paramnum]*a00 + v2->p[paramnum]*a10 + v3->p[paramnum]*a20);
					param_dpdy[paramnum]  = idet * (v1->p[paramnum]*a01 + v2->p[paramnum]*a11 + v3->p[paramnum]*a21);
					param_start[paramnum] = idet * (v1->p[paramnum]*a02 + v2->p[paramnum]*a12 + v3->p[paramnum]*a22);
				}
			}
		}

		int32_t pixels = 0;
		extent_t extent;
		extent.userdata = nullptr;
		for (int32_t curscan = v1yclip; curscan < v3yclip; curscan++)
		{
			BaseType fully = BaseType(curscan) + BaseType(0.5);
			BaseType startx = v1->x + (fully - v1->y) * dxdy_v1v3;
			BaseType stopx;
			if (fully < v2->y)
				stopx = v1->x + (fully - v1->y) * dxdy_v1v2;
			else
				stopx = v2->x + (fully - v2->y) * dxdy_v2v3;
			int32_t istartx = round_coordinate(startx);
			int32_t istopx = round_coordinate(stopx);
			if (istartx > istopx)
				std::swap(istartx, istopx);
			if (!(Flags & POLY_FLAG_NO_CLIPPING))
			{
				istartx = std::max(istartx, cliprect.left());
				istopx = std::min(istopx, cliprect.right() + 1);
			}
			if (istartx >= istopx)
				istartx = istopx = 0;
			extent.startx = istartx;
			extent.stopx = istopx;
			pixels += istopx - istartx;
			BaseType fullstartx = BaseType(istartx) + BaseType(0.5);
			for (int paramnum = 0; paramnum < ParamCount; paramnum++)
			{
				extent.param[paramnum].start = param_start[paramnum] + fullstartx * param_dpdx[paramnum] + fully * param_dpdy[paramnum];
				extent.param[paramnum].dpdx = param_dpdx[paramnum];
			}
			if (draw_pixels) callback(curscan, extent, m_object.last(), 0);
		}
		return pixels;
	}

private:
	objectdata_array m_object;
};

} // namespace mvd
