// MAME's time keeping and scheduling, as a small standalone library: attotime, timers, the scheduler's timeslices and
// quanta, executing devices with their input line queues. It follows MAME's src/emu/attotime.*, schedule.* and diexec.*
// (BSD-3-Clause, copyright-holders: Aaron Giles) at the state the port is checked against (f27c1282a1d, 27 Sep 2026),
// so that a machine built on it runs its devices in the same order, for the same cycles, as MAME does.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace msched {

using attoseconds_t = int64_t;
using seconds_t = int32_t;

constexpr attoseconds_t ATTOSECONDS_PER_SECOND_SQRT = 1'000'000'000;
constexpr attoseconds_t ATTOSECONDS_PER_SECOND = ATTOSECONDS_PER_SECOND_SQRT * ATTOSECONDS_PER_SECOND_SQRT;
constexpr seconds_t ATTOTIME_MAX_SECONDS = 1'000'000'000;
inline constexpr attoseconds_t HZ_TO_ATTOSECONDS(uint32_t hz) { return attoseconds_t(ATTOSECONDS_PER_SECOND / hz); }

class attotime
{
public:
	constexpr attotime() noexcept : m_seconds(0), m_attoseconds(0) {}
	constexpr attotime(seconds_t s, attoseconds_t a) noexcept : m_seconds(s), m_attoseconds(a) {}

	static const attotime zero;
	static const attotime never;

	bool is_zero() const { return m_seconds == 0 && m_attoseconds == 0; }
	bool is_never() const { return m_seconds >= ATTOTIME_MAX_SECONDS; }
	seconds_t seconds() const { return m_seconds; }
	attoseconds_t attoseconds() const { return m_attoseconds; }
	double as_double() const { return double(m_seconds) + double(m_attoseconds) * 1e-18; }
	attoseconds_t as_attoseconds() const
	{
		return (m_seconds == 0) ? m_attoseconds : (m_seconds == -1) ? (m_attoseconds - ATTOSECONDS_PER_SECOND)
			: (m_seconds > 0) ? ATTOSECONDS_PER_SECOND : -ATTOSECONDS_PER_SECOND;
	}
	uint64_t as_ticks(uint32_t frequency) const;
	static attotime from_ticks(uint64_t ticks, uint32_t frequency);
	static attotime from_seconds(int32_t s) { return attotime(s, 0); }
	static attotime from_msec(int64_t ms) { return attotime(seconds_t(ms / 1000), (ms % 1000) * (ATTOSECONDS_PER_SECOND / 1000)); }
	static attotime from_usec(int64_t us) { return attotime(seconds_t(us / 1000000), (us % 1000000) * (ATTOSECONDS_PER_SECOND / 1000000)); }
	static attotime from_nsec(int64_t ns) { return attotime(seconds_t(ns / 1000000000), (ns % 1000000000) * (ATTOSECONDS_PER_SECOND / 1000000000)); }
	static attotime from_hz(uint32_t f) { return (f > 1) ? attotime(0, HZ_TO_ATTOSECONDS(f)) : (f == 1) ? attotime(1, 0) : never; }

	attotime &operator+=(const attotime &r);
	attotime &operator-=(const attotime &r);
	attotime &operator*=(uint32_t factor);
	attotime &operator/=(uint32_t factor);

	seconds_t m_seconds;
	attoseconds_t m_attoseconds;
};

attotime operator+(const attotime &l, const attotime &r);
attotime operator-(const attotime &l, const attotime &r);
inline attotime operator*(const attotime &l, uint32_t f) { attotime t = l; t *= f; return t; }
inline attotime operator*(uint32_t f, const attotime &r) { attotime t = r; t *= f; return t; }
inline attotime operator/(const attotime &l, uint32_t f) { attotime t = l; t /= f; return t; }
inline bool operator==(const attotime &l, const attotime &r) { return l.m_seconds == r.m_seconds && l.m_attoseconds == r.m_attoseconds; }
inline bool operator!=(const attotime &l, const attotime &r) { return !(l == r); }
inline bool operator<(const attotime &l, const attotime &r) { return l.m_seconds < r.m_seconds || (l.m_seconds == r.m_seconds && l.m_attoseconds < r.m_attoseconds); }
inline bool operator<=(const attotime &l, const attotime &r) { return l.m_seconds < r.m_seconds || (l.m_seconds == r.m_seconds && l.m_attoseconds <= r.m_attoseconds); }
inline bool operator>(const attotime &l, const attotime &r) { return r < l; }
inline bool operator>=(const attotime &l, const attotime &r) { return r <= l; }

class scheduler;
class exec_device;

using timer_cb = std::function<void(int32_t param)>;

class timer
{
public:
	void adjust(attotime start_delay, int32_t param = 0, const attotime &period = attotime::never);
	void reset() { adjust(attotime::never); }
	bool enable(bool en);
	bool enabled() const { return m_enabled; }
	attotime elapsed() const;
	attotime remaining() const;
	const attotime &expire() const { return m_expire; }
	int32_t param() const { return m_param; }

private:
	friend class scheduler;
	scheduler *m_scheduler = nullptr;
	timer *m_next = nullptr, *m_prev = nullptr;
	timer_cb m_callback;
	int32_t m_param = 0;
	bool m_enabled = false;
	bool m_temporary = false;
	attotime m_period = attotime::zero;
	attotime m_start = attotime::zero;
	attotime m_expire = attotime::never;
	void schedule_next_period();
};

// input line numbers for the reset and halt lines (MAME's INPUT_LINE_RESET / _HALT)
constexpr int LINE_RESET = 32, LINE_HALT = 33;
constexpr int MAX_LINES = 34;
enum { CLEAR = 0, ASSERT = 1 };
constexpr uint32_t SUSPEND_REASON_HALT = 0x0001, SUSPEND_REASON_RESET = 0x0002, SUSPEND_REASON_TIMESLICE = 0x0020;

// A device that executes, as MAME's device_execute_interface. The owner gives it a clock, the divider from clocks to
// cycles, and the CPU's run / input / reset functions; the CPU decrements *icountptr as it runs.
class exec_device
{
public:
	exec_device(scheduler &s, uint32_t clock, uint32_t clocks_per_cycle);

	std::function<void(int cycles)> run;                // executes until *icountptr <= 0
	std::function<void(int line, int state)> set_input; // execute_set_input
	std::function<void()> device_reset;                 // the CPU's own reset (device_t::reset calls it, see reset())
	int *icountptr = nullptr;
	uint32_t *breakptr = nullptr;   // (optional) set to 2 when the slice is ended from inside an instruction: a translated block
	                                // leaves after that instruction, where the interpreter's loop stops too

	// device_t::reset as far as the execute interface goes: interface_pre_reset (the total cycles to 0, every suspension
	// lifted), then the CPU's device_reset
	void reset();

	attotime local_time() const;
	// local_time in two parts, the sum left to somebody else (a thread that works off what this device writes):
	// base + cycles_to_attotime(cycles)
	void time_parts(attotime &base, uint32_t &cycles) const { base = m_localtime; cycles = executing() ? uint32_t(m_cycles_running - *icountptr) : 0; }
	attotime cycles_to_attotime(uint64_t cycles) const { return clocks_to_attotime(cycles * m_clocks_per_cycle); }
	uint64_t attotime_to_cycles(const attotime &d) const { return attotime_to_clocks(d) / m_clocks_per_cycle; }
	attotime clocks_to_attotime(uint64_t clocks) const;
	uint64_t attotime_to_clocks(const attotime &d) const;
	uint64_t total_cycles() const;
	attoseconds_t minimum_quantum() const { return m_attoseconds_per_cycle; }
	attotime minimum_quantum_time() const { return attotime(0, minimum_quantum()); }
	uint32_t clock() const { return m_clock; }
	bool executing() const;

	void abort_timeslice();
	void eat_cycles(int cycles);
	void adjust_icount(int delta) { if (executing()) *icountptr += delta; }
	void set_input_line(int line, int state);
	void pulse_input_line(int line, const attotime &duration);
	void suspend(uint32_t reason, bool eatcycles);
	void resume(uint32_t reason);
	bool suspended(uint32_t reason) const { return (m_nextsuspend & reason) != 0; }
	int input_state(int line) const { return m_input[line].curstate; }

private:
	friend class scheduler;
	struct input
	{
		int curstate = CLEAR;
		int qindex = 0;
		int queue[32] = {};
	};
	void empty_event_queue(int line);
	void suspend_resume_changed();

	scheduler &m_scheduler;
	uint32_t m_clock, m_clocks_per_cycle;
	attoseconds_t m_attoseconds_per_clock;
	uint64_t m_cycles_per_second;
	attoseconds_t m_attoseconds_per_cycle;
	int m_divshift = 0;
	int32_t m_divisor = 0;
	attotime m_localtime;
	int m_cycles_running = 0, m_cycles_stolen = 0;
	uint64_t m_totalcycles = 0;
	uint32_t m_suspend = 0, m_nextsuspend = 0;
	bool m_eatcycles = false, m_nexteatcycles = false;
	exec_device *m_nextexec = nullptr;
	input m_input[MAX_LINES];
	timer *m_pulse_end[MAX_LINES] = {};
};

class scheduler
{
public:
	scheduler();
	~scheduler();

	// devices execute in the order they are added (MAME: the order of the machine's device tree)
	exec_device &add_device(uint32_t clock, uint32_t clocks_per_cycle);
	timer *timer_alloc(timer_cb cb);
	void timer_set(const attotime &duration, timer_cb cb, int32_t param = 0);
	void synchronize(timer_cb cb, int32_t param = 0) { timer_set(attotime::zero, std::move(cb), param); }

	attotime time() const;
	void timeslice();
	void abort_timeslice();
	void add_quantum(const attotime &quantum, const attotime &duration);
	void set_maximum_quantum(const attotime &q) { m_max_quantum = q; }
	exec_device *executing_device() const { return m_executing; }
	const attotime &basetime() const { return m_basetime; }
	void suspend_resume_changed() { m_suspend_changes_pending = true; }
	timer *first_timer() const { return m_timer_list; }

private:
	friend class timer;
	friend class exec_device;
	struct quantum_slot { attoseconds_t actual, requested; attotime expire; };

	void timer_list_insert(timer &t);
	void timer_list_remove(timer &t);
	void execute_timers();
	void apply_suspend_changes();
	void rebuild_execute_list();
	void compute_perfect_interleave();
	timer *alloc_raw();
	void reclaim(timer *t);

	std::vector<std::unique_ptr<exec_device>> m_devices;
	exec_device *m_execute_list = nullptr;
	exec_device *m_executing = nullptr;
	timer *m_timer_list = nullptr;
	timer *m_inactive_timers = nullptr;
	timer *m_callback_timer = nullptr;
	bool m_callback_timer_modified = false;
	attotime m_callback_timer_expire_time;
	bool m_suspend_changes_pending = true;
	attotime m_basetime;
	attoseconds_t m_quantum_minimum = 0;
	attotime m_max_quantum = attotime::from_hz(60);
	std::vector<quantum_slot> m_quantum_list;   // sorted by requested
	std::vector<std::unique_ptr<timer>> m_timer_storage;
	std::vector<timer *> m_free_timers;
};

inline bool exec_device::executing() const { return m_scheduler.m_executing == this; }

} // namespace msched
