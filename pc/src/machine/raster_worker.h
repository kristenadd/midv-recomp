// The V-Unit's software rasteriser on a thread of its own (MidVUnit::raster_thread): the polygons the game's DMA hands
// the board are drawn into video RAM by a worker while the main CPU goes on, in the order they came. The picture is
// the same pixel for pixel: the main thread waits for the worker before anything else touches video RAM or texture
// RAM - a CPU access to either, a texture change of the machine's own, a change of the visible area. In a race nothing but the
// polygons touch them (measured: no CPU access to either in thousands of frames), so the two run side by side.
//
// Besides the polygons, the copies of the shown page's rows into the frame and the frame's end (the palette applied,
// the picture handed on) are its commands, in their order: the main thread never waits for the drawing at the end of a
// picture - a frame's picture is finished by the worker while the next frame runs (MidVUnit::on_frame_ready,
// frame_sync).
//
// For machines with slow cores and more of them (the Arcade1Up cabinet's four Cortex-A53s): there the rasteriser was
// a fifth of the main thread's time in a race.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "machine/midvunit.h"

// one command: a polygon, the copy of rows [from, to] of a page into the frame, or the end of a frame (page: the
// palette's snapshot)
struct RasterCmd
{
	enum Kind : uint8_t { Quad, Rows, FrameEnd, Pin };   // (Pin: the worker's thread kept on core `page`)
	Kind kind = Quad;
	uint8_t page = 0;
	int16_t from = 0, to = 0;
	VQuad q{};
};

class RasterWorker
{
public:
	explicit RasterWorker(std::function<void(const RasterCmd &)> fn);
	~RasterWorker();
	RasterWorker(const RasterWorker &) = delete;
	RasterWorker &operator=(const RasterWorker &) = delete;

	// main thread: a command (after those queued before it); returns how many have been queued with it
	uint32_t push(const RasterCmd &c);
	// main thread: every queued command done (at once when nothing was queued since the last sync: a CPU access to video
	// or texture RAM syncs, and a texture upload is hundreds of thousands of them)
	void sync()
	{
		const uint32_t h = m_head.load(std::memory_order_relaxed);
		if (h == m_synced) return;
		wait_for(h);
		m_synced = h;
	}
	// main thread: the first `count` commands queued done
	void wait_for(uint32_t count);

private:
	void run();

	std::function<void(const RasterCmd &)> m_run;
	static constexpr uint32_t kSize = 16384;   // power of two; a race picture has up to a few thousand polygons
	std::vector<RasterCmd> m_ring;
	alignas(64) std::atomic<uint32_t> m_head{0};   // commands queued (the main thread's)
	alignas(64) std::atomic<uint32_t> m_tail{0};   // commands done (the worker's)
	alignas(64) std::atomic<bool> m_sleeping{false};
	uint32_t m_synced = 0;   // (the main thread's) commands known done
	std::atomic<bool> m_quit{false};
	std::mutex m_mx;
	std::condition_variable m_cv;
	std::thread m_thread;
};
