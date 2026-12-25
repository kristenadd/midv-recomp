// The screen_device stand-in of voodoo_compat.h: MAME's src/emu/screen.cpp (BSD-3-Clause, copyright-holders: Aaron
// Giles) as far as the Voodoo uses it: the beam position, configure(), the VBLANK and scanline-0 timers, update_partial.
#include "voodoo_compat.h"

namespace mvd {

void screen_device::start(int width, int height, const rectangle &visarea, attotime frame_period)
{
	m_vblank_begin_timer = m_machine.sched->timer_alloc([this](int32_t param) { m_machine.settled(); vblank_begin(param); });
	m_vblank_end_timer = m_machine.sched->timer_alloc([this](int32_t param) { m_machine.settled(); vblank_end(param); });
	m_scanline0_timer = m_machine.sched->timer_alloc([this](int32_t) { m_machine.settled(); reset_partial_updates(); });

	m_width = width;
	m_height = height;
	m_visarea = visarea;
	m_frame_period = frame_period.as_attoseconds();

	// as MAME's device_start: configure, then the VBLANK times from 0
	configure(m_width, m_height, m_visarea, attotime(0, m_frame_period));
	m_vblank_start_time = attotime::zero;
	m_vblank_end_time = attotime(0, m_vblank_period);
}

void screen_device::realloc_screen_bitmaps()
{
	int const effwidth = std::max(m_max_width, m_visarea.right() + 1);
	int const effheight = std::max(m_height, m_visarea.bottom() + 1);
	if (m_bitmap.width() < effwidth || m_bitmap.height() < effheight)
		m_bitmap.allocate(std::max(effwidth, m_bitmap.width()), std::max(effheight, m_bitmap.height()));
}

void screen_device::configure(int width, int height, const rectangle &visarea, attotime frame_period)
{
	m_max_width = std::max(m_max_width, width);
	m_width = width;
	m_height = height;
	m_visarea = visarea;

	realloc_screen_bitmaps();

	m_frame_period = frame_period.as_attoseconds();
	m_scantime = m_frame_period / height;
	m_pixeltime = m_frame_period / (height * width);
	m_vblank_period = m_scantime * (height - visarea.height());

	// if the frame period was reduced so that we are now past the end of the frame, call the VBLANK start timer now;
	// otherwise, adjust it for the future
	attoseconds_t const delta = (m_machine.time() - m_vblank_start_time).as_attoseconds();
	if (delta >= m_frame_period)
		vblank_begin(0);
	else
		m_vblank_begin_timer->adjust(time_until_vblank_start());

	// if we are on scanline 0 already, call the scanline 0 timer by hand now; otherwise, adjust it for the future
	if (vpos() == 0)
		reset_partial_updates();
	else
		m_scanline0_timer->adjust(time_until_pos(0));

	if (configure_cb)
		configure_cb();
}

int screen_device::vpos() const
{
	attoseconds_t delta = (m_machine.time() - m_vblank_start_time).as_attoseconds();
	delta += m_pixeltime / 2;
	if (delta < 0)
		delta += m_frame_period;
	int const vpos = int(delta / m_scantime);
	return (m_visarea.bottom() + 1 + vpos) % m_height;
}

int screen_device::hpos() const
{
	attoseconds_t delta = (m_machine.time() - m_vblank_start_time).as_attoseconds();
	delta += m_pixeltime / 2;
	if (delta < 0)
		delta += m_frame_period;
	int const vpos = int(delta / m_scantime);
	delta -= vpos * m_scantime;
	return int(delta / m_pixeltime);
}

attotime screen_device::time_until_pos(int vpos, int hpos) const
{
	vpos += m_height - (m_visarea.bottom() + 1);
	vpos %= m_height;
	attoseconds_t targetdelta = attoseconds_t(vpos) * m_scantime + attoseconds_t(hpos) * m_pixeltime;
	attoseconds_t const curdelta = (m_machine.time() - m_vblank_start_time).as_attoseconds();
	if (targetdelta <= curdelta + m_pixeltime / 2)
		targetdelta += m_frame_period;
	while (targetdelta <= curdelta)
		targetdelta += m_frame_period;
	return attotime(0, targetdelta - curdelta);
}

attotime screen_device::time_until_vblank_end() const
{
	attotime target_time = m_vblank_end_time;
	if (!vblank())
		target_time += attotime(0, m_frame_period);
	return target_time - m_machine.time();
}

bool screen_device::update_partial(int scanline)
{
	if (!update_fn)
		return false;

	// skip if we already rendered this line
	if (scanline < m_last_partial_scan)
		return false;

	// skip if we already rendered this frame (a CPU timeslice in the previous frame while scanline 0 already started)
	if (m_last_partial_scan == 0 && m_last_partial_reset > m_machine.time())
		return false;

	// set the range of scanlines to render
	rectangle clip(m_visarea);
	clip.sety(std::max(clip.top(), m_last_partial_scan), std::min(clip.bottom(), scanline));
	if (clip.top() > clip.bottom())
		return false;

	u32 const flags = update_fn(m_bitmap, clip);
	m_changed |= (~flags & UPDATE_HAS_NOT_CHANGED) != 0;
	m_last_partial_scan = scanline + 1;
	return true;
}

void screen_device::reset_partial_updates()
{
	m_last_partial_reset = m_machine.time();
	m_last_partial_scan = 0;
	m_scanline0_timer->adjust(time_until_pos(0));
}

void screen_device::complete_frame()
{
	// video_manager::finish_screen_updates
	update_partial(m_visarea.bottom());

	// the visible area, as MAME's render target takes it
	int const w = m_visarea.width(), h = m_visarea.height();
	if (m_frame.width() != w || m_frame.height() != h)
		m_frame.allocate(w, h);
	for (int y = 0; copy_frame && y < h; y++)
		std::memcpy(&m_frame.pix(y), &m_bitmap.pix(m_visarea.min_y + y, m_visarea.min_x), size_t(w) * 4);
	m_frame_changed = m_changed;
	m_changed = false;
	m_frame_valid = true;
	if (frame_cb)
		frame_cb();
}

void screen_device::vblank_begin(s32)
{
	m_vblank_start_time = m_machine.time();
	m_vblank_end_time = m_vblank_start_time + attotime(0, m_vblank_period);

	// the primary screen updates before VBLANK (no VIDEO_UPDATE_AFTER_VBLANK)
	complete_frame();

	m_vblank_begin_timer->adjust(time_until_vblank_start());
	if (m_vblank_period == 0)
		vblank_end(0);
	else
		m_vblank_end_timer->adjust(time_until_vblank_end());
}

void screen_device::vblank_end(s32)
{
	m_frame_number++;
}

} // namespace mvd
