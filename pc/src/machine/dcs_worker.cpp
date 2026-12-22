#include "dcs_worker.h"

#include <algorithm>
#include <chrono>

#include "../audio/dcs.h"

#include "../platform/os.h"
using os::cpu_relax;

namespace {
using clk = std::chrono::steady_clock;
uint64_t ns_since(clk::time_point t0) { return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(clk::now() - t0).count()); }
}

DcsWorker::DcsWorker(Dcs1 &dcs, int core) : m_dcs(dcs), m_ring(kSize, Item{0.0, 0}), m_core(core)
{
	m_thread = std::thread([this] { run(); });
}

DcsWorker::~DcsWorker()
{
	drain();
	{
		std::lock_guard<std::mutex> lk(m_mx);
		m_quit.store(true);
	}
	m_cv.notify_one();
	if (m_thread.joinable()) m_thread.join();
}

bool DcsWorker::worthwhile()
{
	return std::thread::hardware_concurrency() >= 4;
}

void DcsWorker::advance(double adsp_cycles) { push({adsp_cycles, 0}); }
void DcsWorker::advance_delta(double adsp_cycles) { push({adsp_cycles, 1}); }
void DcsWorker::write(uint8_t data) { push({double(data), 2}); }
void DcsWorker::reset_line(int state) { push({double(state), 3}); }

// one event, by whoever runs the DSP (the worker, or drain on the main thread), in ring order
void DcsWorker::run_item(const Item &it)
{
	if (it.kind == 0) { m_dcs.advance(it.v); return; }
	if (it.kind == 1)
	{
		// MidVUnit::sync_dcs
		const double use = std::max(0.0, it.v - m_ahead);
		m_ahead = std::max(0.0, m_ahead - it.v);
		if (use > 0) m_dcs.advance(use);
		return;
	}
	if (it.kind == 3) { m_dcs.reset_w(int(it.v)); return; }
	// MidVUnit::dcs_write: the previous byte consumed first, then this one
	for (int guard = 0; m_dcs.input_full() && guard < 100; guard++)
	{
		m_dcs.advance(100);
		m_ahead += 100;
	}
	m_dcs.data_w(uint8_t(it.v));
}

void DcsWorker::push(const Item &it)
{
	const uint32_t h = m_head.load(std::memory_order_relaxed);
	if (h - m_tail.load(std::memory_order_acquire) >= kSize) { stat_full_drains++; drain(); }   // ring full: the worker is far behind, catch up here
	m_ring[h & (kSize - 1)] = it;
	m_head.store(h + 1, std::memory_order_seq_cst);
	// the worker announces its sleep before it checks the ring a last time (both seq_cst), so either it sees this slice or we see it asleep
	if (m_sleeping.load(std::memory_order_seq_cst))
	{
		std::lock_guard<std::mutex> lk(m_mx);
		m_cv.notify_one();
	}
}

void DcsWorker::drain()
{
	stat_drains++;
	const uint32_t h = m_head.load(std::memory_order_relaxed);
	for (;;)
	{
		if (m_tail.load(std::memory_order_acquire) == h) return;
		// The worker asleep (or not yet woken by the OS): run the rest here, so that the frame never waits for the thread to be
		// scheduled. Whoever holds m_running runs the DSP, one slice at a time, in ring order, so the result is the same either
		// way. A worker that is awake is left to do its slices: catching it between two of them and taking all the rest put
		// the sound CPU back on the main thread - a tenth of its time on the cabinet's Cortex-A53 (steal_awake: as before).
		if ((steal_awake || m_sleeping.load(std::memory_order_seq_cst)) && !m_running.exchange(true, std::memory_order_acquire))
		{
			const auto t0 = clk::now();
			uint32_t t = m_tail.load(std::memory_order_relaxed);
			stat_main_items += h - t;
			for (; t != h; t++) run_item(m_ring[t & (kSize - 1)]);
			m_tail.store(t, std::memory_order_release);
			m_running.store(false, std::memory_order_release);
			m_busy_ns.fetch_add(ns_since(t0), std::memory_order_relaxed);
			return;
		}
		cpu_relax();   // the worker is in the middle of one slice (a few microseconds)
	}
}

double DcsWorker::take_busy_ms()
{
	return double(m_busy_ns.exchange(0, std::memory_order_relaxed)) * 1e-6;
}

void DcsWorker::run()
{
#ifdef _WIN32
	os::thread_raise_priority();
#endif
	if (m_core >= 0) { os::pin_thread_to_core(m_core); os::thread_raise_priority(); }
	int idle = 0;
	for (;;)
	{
		if (m_tail.load(std::memory_order_relaxed) != m_head.load(std::memory_order_acquire) && !m_running.exchange(true, std::memory_order_acquire))
		{
			// one slice per claim, so that a drain on the main thread never waits longer than one slice
			const auto t0 = clk::now();
			const uint32_t t = m_tail.load(std::memory_order_relaxed);
			const bool work = t != m_head.load(std::memory_order_acquire);
			if (work)
			{
				run_item(m_ring[t & (kSize - 1)]);
				stat_worker_items++;
				m_tail.store(t + 1, std::memory_order_release);
			}
			m_running.store(false, std::memory_order_release);
			if (work) m_busy_ns.fetch_add(ns_since(t0), std::memory_order_relaxed);
			idle = 0;
			continue;
		}
		if (m_quit.load(std::memory_order_relaxed)) return;
		// during a frame the next slice comes within microseconds: spin a little before sleeping
		if (++idle < 3000) { cpu_relax(); continue; }
		std::unique_lock<std::mutex> lk(m_mx);
		m_sleeping.store(true, std::memory_order_seq_cst);
		m_cv.wait(lk, [&] { return m_quit.load() || m_head.load(std::memory_order_seq_cst) != m_tail.load(std::memory_order_relaxed); });
		m_sleeping.store(false, std::memory_order_seq_cst);
		idle = 0;
	}
}
