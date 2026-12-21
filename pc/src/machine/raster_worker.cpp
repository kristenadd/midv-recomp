// See raster_worker.h.
#include "raster_worker.h"

#include "platform/os.h"

RasterWorker::RasterWorker(std::function<void(const RasterCmd &)> fn) : m_run(std::move(fn)), m_ring(kSize)
{
	m_thread = std::thread([this] { run(); });
}

RasterWorker::~RasterWorker()
{
	{
		std::lock_guard<std::mutex> g(m_mx);
		m_quit.store(true);
	}
	m_cv.notify_one();
	if (m_thread.joinable()) m_thread.join();
}

uint32_t RasterWorker::push(const RasterCmd &c)
{
	const uint32_t h = m_head.load(std::memory_order_relaxed);
	// (a full ring: the worker is a picture's worth behind - wait for a place)
	while (h - m_tail.load(std::memory_order_acquire) >= kSize) os::cpu_relax();
	m_ring[h & (kSize - 1)] = c;
	m_head.store(h + 1);   // (sequentially consistent: against the worker's m_sleeping, below)
	if (m_sleeping.load())
	{
		std::lock_guard<std::mutex> g(m_mx);
		m_cv.notify_one();
	}
	return h + 1;
}

void RasterWorker::wait_for(uint32_t count)
{
	// (the worker is drawing: a short wait; spin first, then give the core away)
	for (int spins = 0; int32_t(m_tail.load(std::memory_order_acquire) - count) < 0; spins++)
	{
		if (spins < 4000) os::cpu_relax();
		else std::this_thread::yield();
	}
}

void RasterWorker::sync() { wait_for(m_head.load(std::memory_order_relaxed)); }


void RasterWorker::run()
{
	uint32_t t = 0;
	for (;;)
	{
		if (t == m_head.load(std::memory_order_acquire))
		{
			// nothing queued: spin a little (the next polygon usually comes within microseconds), then sleep
			int spins = 0;
			while (t == m_head.load(std::memory_order_acquire) && spins < 2000 && !m_quit.load(std::memory_order_relaxed)) { os::cpu_relax(); spins++; }
			if (t == m_head.load(std::memory_order_acquire))
			{
				std::unique_lock<std::mutex> lk(m_mx);
				m_sleeping.store(true);
				m_cv.wait(lk, [&] { return t != m_head.load() || m_quit.load(); });
				m_sleeping.store(false);
			}
			if (m_quit.load() && t == m_head.load()) return;
			continue;
		}
		m_run(m_ring[t & (kSize - 1)]);
		m_tail.store(++t, std::memory_order_release);
	}
}
