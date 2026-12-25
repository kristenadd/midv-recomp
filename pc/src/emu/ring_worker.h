// A thread that runs a machine's part from a ring of small items, in order (one thread writes, the worker reads): the
// Zeus 2's drawing and the DCS2 board's CPU on cores of their own (machine/midzeus2.cpp, MidZeus2::threads).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "../platform/os.h"

template <class Item>
class RingWorker
{
public:
	// size: a power of two. core: the core the thread is pinned to, -1 any. batch: a power of two, the worker sees new items
	// after that many at the latest. spins: how long the worker stays awake with nothing to do
	RingWorker(uint32_t size, int core, std::function<void(const Item &)> run, uint32_t batch = 32, int spins = 6000)
		: m_ring(size), m_mask(size - 1), m_batch(batch - 1), m_spins(spins), m_core(core), m_run(std::move(run)), m_thread([this] { loop(); }) {}
	~RingWorker()
	{
		sync();
		{ std::lock_guard<std::mutex> g(m_mx); m_quit.store(true); }
		m_cv.notify_one();
		m_thread.join();
	}
	// (the writer's calls) an item; the worker sees it at the next flush, or once a few have gathered
	void push(const Item &it)
	{
		if (m_put - m_tail_seen > m_mask)
		{
			flush();
			uint32_t spins = 0;
			while (m_put - (m_tail_seen = m_tail.load(std::memory_order_acquire)) > m_mask) pause(spins);
		}
		m_ring[m_put++ & m_mask] = it;
		if ((m_put & m_batch) == 0) flush();
	}
	// (a hint: the places some way ahead are written soon)
	void prefetch(uint32_t ahead) const { __builtin_prefetch(&m_ring[(m_put + ahead) & m_mask], 1); }
	// n items at once: make(0) to make(n - 1)
	template <class Make> void push_many(uint32_t n, Make make)
	{
		if (m_put + n - m_tail_seen > m_mask) { for (uint32_t i = 0; i < n; i++) push(make(i)); return; }
		for (uint32_t i = 0; i < n; i++) m_ring[(m_put + i) & m_mask] = make(i);
		m_put += n;
		if (n) flush();
	}
	void flush()
	{
		if (m_head.load(std::memory_order_relaxed) == m_put) return;
		m_head.store(m_put, std::memory_order_seq_cst);
		if (m_sleeping.load(std::memory_order_seq_cst))
		{
			{ std::lock_guard<std::mutex> g(m_mx); }
			m_cv.notify_one();
		}
	}
	uint32_t mark() const { return m_put; }
	// until the worker has done every item before `mark`; what it wrote is seen then
	void wait(uint32_t mark)
	{
		flush();
		if (int32_t(mark - m_tail.load(std::memory_order_acquire)) <= 0) return;
		const double t0 = os::seconds();
		uint32_t spins = 0;
		while (int32_t(mark - m_tail.load(std::memory_order_acquire)) > 0) pause(spins);
		waited += os::seconds() - t0;
	}
	void sync() { wait(m_put); }
	double waited = 0.0;   // (the writer's) seconds spent waiting for the worker, in all

private:
	static void pause(uint32_t &spins) { if (++spins < 20000) os::cpu_relax(); else std::this_thread::yield(); }
	void loop()
	{
		if (m_core >= 0) { os::pin_thread_to_core(m_core); os::thread_raise_priority(); }
		uint32_t t = 0;
		int idle = 0;
		for (;;)
		{
			const uint32_t h = m_head.load(std::memory_order_acquire);
			if (t != h)
			{
				for (; t != h; t++)
				{
					m_run(m_ring[t & m_mask]);
					m_tail.store(t + 1, std::memory_order_release);
				}
				idle = 0;
				continue;
			}
			if (m_quit.load(std::memory_order_relaxed)) return;
			if (++idle < m_spins) { os::cpu_relax(); continue; }   // (the next item mostly comes within microseconds; awake for longer: slower on the cabinet)
			std::unique_lock<std::mutex> lk(m_mx);
			m_sleeping.store(true, std::memory_order_seq_cst);
			m_cv.wait(lk, [&] { return m_quit.load() || m_head.load(std::memory_order_seq_cst) != t; });
			m_sleeping.store(false, std::memory_order_seq_cst);
			idle = 0;
		}
	}

	std::vector<Item> m_ring;
	const uint32_t m_mask, m_batch;
	const int m_spins;
	const int m_core;
	std::function<void(const Item &)> m_run;
	// (each side's own on lines of its own: the worker reads what stands above for every item)
	alignas(64) uint32_t m_put = 0;        // (the writer's)
	uint32_t m_tail_seen = 0;
	alignas(64) std::atomic<uint32_t> m_head{0};
	alignas(64) std::atomic<uint32_t> m_tail{0};
	alignas(64) std::atomic<bool> m_sleeping{false};
	alignas(64) std::atomic<bool> m_quit{false};
	std::mutex m_mx;
	std::condition_variable m_cv;
	std::thread m_thread;   // (last: it uses all of the above)
};
