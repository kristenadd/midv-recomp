// MAME's time keeping and scheduling -- see mame_sched.h
#include "mame_sched.h"

#include <algorithm>
#include <cassert>

namespace msched {

namespace {
#if UINTPTR_MAX > 0xffffffffu
inline uint32_t divu_64x32_rem(uint64_t a, uint32_t b, uint32_t &rem) { rem = uint32_t(a % b); return uint32_t(a / b); }
inline uint32_t divu_64x32(uint64_t a, uint32_t b) { return uint32_t(a / b); }
inline uint64_t divu_64x64(uint64_t a, uint64_t b) { return a / b; }
#else
// A 32-bit processor divides 64 bits in a library routine of a hundred steps and more (a tenth of Cruis'n Exotica's time
// on the cabinet's Cortex-A53). The quotients here fit 32 bits: a double's division gives them to within one, and the
// remainder, exact in integers, puts that right - the same results.
inline double u64d(uint64_t a) { return double(uint32_t(a >> 32)) * 4294967296.0 + double(uint32_t(a)); }
inline uint32_t divu_64x32_rem(uint64_t a, uint32_t b, uint32_t &rem)
{
	if (!(a >> 32)) { rem = uint32_t(a) % b; return uint32_t(a) / b; }
	if (uint32_t(a >> 32) >= b) { rem = uint32_t(a % b); return uint32_t(a / b); }
	const double qd = u64d(a) / double(b);
	uint32_t q = qd >= 4294967295.0 ? 4294967295u : uint32_t(qd);
	int64_t r = int64_t(a - uint64_t(q) * b);
	while (r < 0) { q--; r += b; }
	while (r >= int64_t(b)) { q++; r -= b; }
	rem = uint32_t(r);
	return q;
}
inline uint32_t divu_64x32(uint64_t a, uint32_t b) { uint32_t r; return divu_64x32_rem(a, b, r); }
inline uint64_t divu_64x64(uint64_t a, uint64_t b)
{
	const double qd = u64d(a) / u64d(b);
	if (qd >= 4294967290.0 || b >> 62) return a / b;
	uint32_t q = uint32_t(qd);
	int64_t r = int64_t(a - uint64_t(q) * b);
	while (r < 0) { q--; r += int64_t(b); }
	while (r >= int64_t(b)) { q++; r -= int64_t(b); }
	return q;
}
#endif
inline uint64_t mulu_32x32(uint32_t a, uint32_t b) { return uint64_t(a) * b; }
inline int64_t mul_32x32(int32_t a, int32_t b) { return int64_t(a) * b; }
}

const attotime attotime::zero(0, 0);
const attotime attotime::never(ATTOTIME_MAX_SECONDS, 0);

// ---- attotime ----------------------------------------------------------------------------------------------------

attotime operator+(const attotime &l, const attotime &r)
{
	if (l.m_seconds >= ATTOTIME_MAX_SECONDS || r.m_seconds >= ATTOTIME_MAX_SECONDS)
		return attotime::never;
	attotime t(l.m_seconds + r.m_seconds, l.m_attoseconds + r.m_attoseconds);
	if (t.m_attoseconds >= ATTOSECONDS_PER_SECOND) { t.m_attoseconds -= ATTOSECONDS_PER_SECOND; t.m_seconds++; }
	if (t.m_seconds >= ATTOTIME_MAX_SECONDS) return attotime::never;
	return t;
}

attotime operator-(const attotime &l, const attotime &r)
{
	if (l.m_seconds >= ATTOTIME_MAX_SECONDS)
		return attotime::never;
	attotime t(l.m_seconds - r.m_seconds, l.m_attoseconds - r.m_attoseconds);
	if (t.m_attoseconds < 0) { t.m_attoseconds += ATTOSECONDS_PER_SECOND; t.m_seconds--; }
	return t;
}

attotime &attotime::operator+=(const attotime &r) { return *this = *this + r; }
attotime &attotime::operator-=(const attotime &r) { return *this = *this - r; }

attotime &attotime::operator*=(uint32_t factor)
{
	if (m_seconds >= ATTOTIME_MAX_SECONDS) return *this = never;
	if (factor == 0) return *this = zero;
	uint32_t attolo;
	const uint32_t attohi = divu_64x32_rem(uint64_t(m_attoseconds), uint32_t(ATTOSECONDS_PER_SECOND_SQRT), attolo);
	uint64_t temp = mulu_32x32(attolo, factor);
	uint32_t reslo;
	temp = divu_64x32_rem(temp, uint32_t(ATTOSECONDS_PER_SECOND_SQRT), reslo);
	temp += mulu_32x32(attohi, factor);
	uint32_t reshi;
	temp = divu_64x32_rem(temp, uint32_t(ATTOSECONDS_PER_SECOND_SQRT), reshi);
	temp += mulu_32x32(uint32_t(m_seconds), factor);
	if (temp >= uint64_t(ATTOTIME_MAX_SECONDS)) return *this = never;
	m_seconds = seconds_t(temp);
	m_attoseconds = attoseconds_t(reslo) + mul_32x32(int32_t(reshi), int32_t(ATTOSECONDS_PER_SECOND_SQRT));
	return *this;
}

attotime &attotime::operator/=(uint32_t factor)
{
	if (m_seconds >= ATTOTIME_MAX_SECONDS) return *this = never;
	if (factor == 0) return *this;
	uint32_t attolo;
	const uint32_t attohi = divu_64x32_rem(uint64_t(m_attoseconds), uint32_t(ATTOSECONDS_PER_SECOND_SQRT), attolo);
	uint32_t remainder;
	m_seconds = seconds_t(divu_64x32_rem(uint64_t(uint32_t(m_seconds)), factor, remainder));
	uint64_t temp = uint64_t(attohi) + mulu_32x32(remainder, uint32_t(ATTOSECONDS_PER_SECOND_SQRT));
	const uint32_t reshi = divu_64x32_rem(temp, factor, remainder);
	temp = attolo + mulu_32x32(remainder, uint32_t(ATTOSECONDS_PER_SECOND_SQRT));
	const uint32_t reslo = divu_64x32_rem(temp, factor, remainder);
	m_attoseconds = attoseconds_t(reslo) + attoseconds_t(mulu_32x32(reshi, uint32_t(ATTOSECONDS_PER_SECOND_SQRT)));
	if (remainder >= factor / 2)
		if (++m_attoseconds >= ATTOSECONDS_PER_SECOND) { m_attoseconds = 0; m_seconds++; }
	return *this;
}

uint64_t attotime::as_ticks(uint32_t frequency) const
{
	// The whole ticks in the fraction of a second, rounded down: a double's estimate is within one of them, and what is
	// left over (it fits 64 bits, so the products may wrap) puts it right.
	const double est = (double(uint32_t(uint64_t(m_attoseconds) >> 32)) * 4294967296.0 + double(uint32_t(m_attoseconds))) * 1e-18 * double(frequency);
	uint32_t fracticks = uint32_t(est);
	int64_t left = int64_t(uint64_t(m_attoseconds) * frequency - uint64_t(fracticks) * uint64_t(ATTOSECONDS_PER_SECOND));
	if (left < 0) fracticks--;
	else if (left >= ATTOSECONDS_PER_SECOND) fracticks++;
	return mulu_32x32(uint32_t(m_seconds), frequency) + fracticks;
}

attotime attotime::from_ticks(uint64_t ticks, uint32_t frequency)
{
	if (frequency == 0) return never;
	const attoseconds_t per_tick = HZ_TO_ATTOSECONDS(frequency);
	if (ticks < frequency) return attotime(0, attoseconds_t(ticks) * per_tick);
	uint32_t remainder;
	const int32_t secs = int32_t(divu_64x32_rem(ticks, frequency, remainder));
	return attotime(secs, attoseconds_t(uint64_t(remainder) * uint64_t(per_tick)));
}

// ---- timers ------------------------------------------------------------------------------------------------------

void timer::adjust(attotime start_delay, int32_t param, const attotime &period)
{
	if (m_scheduler->m_callback_timer == this)
		m_scheduler->m_callback_timer_modified = true;
	m_param = param;
	m_enabled = true;
	if (start_delay.seconds() < 0)
		start_delay = attotime::zero;
	m_start = m_scheduler->time();
	m_expire = m_start + start_delay;
	m_period = period;
	m_scheduler->timer_list_remove(*this);
	m_scheduler->timer_list_insert(*this);
	if (this == m_scheduler->first_timer())
		m_scheduler->abort_timeslice();
}

bool timer::enable(bool en)
{
	const bool old = m_enabled;
	if (old != en)
	{
		m_enabled = en;
		m_scheduler->timer_list_remove(*this);
		m_scheduler->timer_list_insert(*this);
	}
	return old;
}

attotime timer::elapsed() const { return m_scheduler->time() - m_start; }

attotime timer::remaining() const
{
	const attotime cur = m_scheduler->time();
	return cur >= m_expire ? attotime::zero : m_expire - cur;
}

void timer::schedule_next_period()
{
	m_start = m_expire;
	m_expire += m_period;
	m_scheduler->timer_list_remove(*this);
	m_scheduler->timer_list_insert(*this);
}

// ---- executing devices ---------------------------------------------------------------------------------------------

exec_device::exec_device(scheduler &s, uint32_t clock, uint32_t clocks_per_cycle)
	: m_scheduler(s), m_clock(clock), m_clocks_per_cycle(clocks_per_cycle)
{
	m_attoseconds_per_clock = HZ_TO_ATTOSECONDS(clock);
	// interface_clock_changed: cycles per second as the CPU's execute_clocks_to_cycles rounds them
	m_cycles_per_second = (uint64_t(clock) + clocks_per_cycle - 1) / clocks_per_cycle;
	m_attoseconds_per_cycle = HZ_TO_ATTOSECONDS(uint32_t(m_cycles_per_second));
	attoseconds_t attos = m_attoseconds_per_cycle;
	m_divshift = 0;
	while (attos >= (attoseconds_t(1) << 31)) { m_divshift++; attos >>= 1; }
	m_divisor = int32_t(attos);
	for (int i = 0; i < MAX_LINES; i++)
		m_pulse_end[i] = s.timer_alloc([this, i](int32_t) { set_input_line(i, CLEAR); });
}

bool exec_device::executing() const { return m_scheduler.m_executing == this; }

attotime exec_device::clocks_to_attotime(uint64_t clocks) const
{
	if (clocks < m_clock) return attotime(0, attoseconds_t(clocks) * m_attoseconds_per_clock);
	uint32_t remainder;
	const uint32_t quotient = divu_64x32_rem(clocks, m_clock, remainder);
	return attotime(seconds_t(quotient), attoseconds_t(uint64_t(remainder) * uint64_t(m_attoseconds_per_clock)));
}

uint64_t exec_device::attotime_to_clocks(const attotime &d) const
{
	return mulu_32x32(uint32_t(d.seconds()), m_clock) + divu_64x64(uint64_t(d.attoseconds()), uint64_t(m_attoseconds_per_clock));
}

attotime exec_device::local_time() const
{
	if (executing())
		return m_localtime + cycles_to_attotime(uint64_t(m_cycles_running - *icountptr));
	return m_localtime;
}

uint64_t exec_device::total_cycles() const
{
	return executing() ? m_totalcycles + uint64_t(m_cycles_running - *icountptr) : m_totalcycles;
}

void exec_device::abort_timeslice()
{
	if (!executing()) return;
	if (icountptr && *icountptr > 0)
	{
		m_cycles_stolen += *icountptr;
		m_cycles_running -= *icountptr;
		*icountptr = 0;
		if (breakptr && !*breakptr) *breakptr = 2;
	}
}

void exec_device::eat_cycles(int cycles)
{
	if (!executing()) return;
	*icountptr = (cycles > *icountptr) ? 0 : (*icountptr - cycles);
	if (*icountptr <= 0 && breakptr && !*breakptr) *breakptr = 2;
}

void exec_device::suspend_resume_changed()
{
	m_scheduler.suspend_resume_changed();
	abort_timeslice();
}

void exec_device::suspend(uint32_t reason, bool eatcycles)
{
	m_nextsuspend |= reason;
	m_nexteatcycles = eatcycles;
	suspend_resume_changed();
}

void exec_device::resume(uint32_t reason)
{
	m_nextsuspend &= ~reason;
	suspend_resume_changed();
}

void exec_device::set_input_line(int line, int state)
{
	input &in = m_input[line];
	int idx = in.qindex++;
	if (idx >= int(std::size(in.queue)))
	{
		in.qindex--;
		empty_event_queue(line);
		idx = in.qindex++;
	}
	if (idx < int(std::size(in.queue)))
	{
		in.queue[idx] = state;
		if (idx == 0)
			m_scheduler.synchronize([this, line](int32_t) { empty_event_queue(line); });
	}
}

void exec_device::empty_event_queue(int line)
{
	input &in = m_input[line];
	for (int i = 0; i < in.qindex; i++)
	{
		in.curstate = in.queue[i];
		if (line == LINE_RESET)
		{
			if (in.curstate == ASSERT)
				suspend(SUSPEND_REASON_RESET, true);
			else if (suspended(SUSPEND_REASON_RESET))
			{
				reset();
				resume(SUSPEND_REASON_RESET);
			}
		}
		else if (line == LINE_HALT)
		{
			if (in.curstate == ASSERT) suspend(SUSPEND_REASON_HALT, true);
			else resume(SUSPEND_REASON_HALT);
		}
		else if (set_input)
			set_input(line, in.curstate);
	}
	in.qindex = 0;
}

void exec_device::reset()
{
	m_totalcycles = 0;
	resume(~0u);
	if (device_reset) device_reset();
}

void exec_device::pulse_input_line(int line, const attotime &duration)
{
	const attotime expiry = m_pulse_end[line]->expire();
	if (duration == attotime::zero)
	{
		if (expiry.is_never() || expiry <= m_scheduler.time())
		{
			set_input_line(line, ASSERT);
			set_input_line(line, CLEAR);
		}
	}
	else
	{
		const attotime target_time = local_time() + duration;
		if (expiry.is_never() || target_time > expiry)
		{
			set_input_line(line, ASSERT);
			m_pulse_end[line]->adjust(target_time - m_scheduler.time(), line);
		}
	}
}

// ---- the scheduler -----------------------------------------------------------------------------------------------

scheduler::scheduler() = default;
scheduler::~scheduler() = default;

exec_device &scheduler::add_device(uint32_t clock, uint32_t clocks_per_cycle)
{
	m_devices.push_back(std::make_unique<exec_device>(*this, clock, clocks_per_cycle));
	m_execute_list = nullptr;
	compute_perfect_interleave();
	return *m_devices.back();
}

timer *scheduler::alloc_raw()
{
	if (!m_free_timers.empty())
	{
		timer *t = m_free_timers.back();
		m_free_timers.pop_back();
		return t;
	}
	m_timer_storage.push_back(std::make_unique<timer>());
	return m_timer_storage.back().get();
}

void scheduler::reclaim(timer *t)
{
	t->m_callback = nullptr;
	m_free_timers.push_back(t);
}

timer *scheduler::timer_alloc(timer_cb cb)
{
	timer *t = alloc_raw();
	*t = timer();
	t->m_scheduler = this;
	t->m_callback = std::move(cb);
	t->m_period = attotime::never;
	t->m_start = time();
	t->m_expire = attotime::never;
	t->m_enabled = false;
	t->m_temporary = false;
	timer_list_insert(*t);
	return t;
}

void scheduler::timer_set(const attotime &duration, timer_cb cb, int32_t param)
{
	timer *t = alloc_raw();
	*t = timer();
	t->m_scheduler = this;
	t->m_callback = std::move(cb);
	t->m_param = param;
	t->m_temporary = true;
	t->m_period = attotime::never;
	t->m_start = time();
	t->m_expire = t->m_start + duration;
	t->m_enabled = !t->m_expire.is_never();
	timer_list_insert(*t);
	if (t == m_timer_list)
		abort_timeslice();
}

attotime scheduler::time() const
{
	if (m_callback_timer) return m_callback_timer_expire_time;
	return m_executing ? m_executing->local_time() : m_basetime;
}

void scheduler::abort_timeslice()
{
	if (m_executing) m_executing->abort_timeslice();
}

void scheduler::timer_list_insert(timer &t)
{
	if (!t.m_expire.is_never() && t.m_enabled)
	{
		timer *prev = nullptr;
		for (timer *cur = m_timer_list; cur; prev = cur, cur = cur->m_next)
		{
			if (cur->m_expire > t.m_expire)
			{
				t.m_prev = prev;
				t.m_next = cur;
				if (prev) prev->m_next = &t; else m_timer_list = &t;
				cur->m_prev = &t;
				return;
			}
		}
		if (prev) prev->m_next = &t; else m_timer_list = &t;
		t.m_prev = prev;
		t.m_next = nullptr;
	}
	else
	{
		if (m_inactive_timers) m_inactive_timers->m_prev = &t;
		t.m_next = m_inactive_timers;
		t.m_prev = nullptr;
		m_inactive_timers = &t;
	}
}

void scheduler::timer_list_remove(timer &t)
{
	if (t.m_prev) t.m_prev->m_next = t.m_next;
	else if (&t == m_timer_list) m_timer_list = t.m_next;
	else if (&t == m_inactive_timers) m_inactive_timers = t.m_next;
	if (t.m_next) t.m_next->m_prev = t.m_prev;
	t.m_prev = t.m_next = nullptr;
}

void scheduler::execute_timers()
{
	while (m_timer_list && m_timer_list->m_expire <= m_basetime)
	{
		timer &t = *m_timer_list;
		const bool was_enabled = t.m_enabled;
		if (t.m_period.is_zero() || t.m_period.is_never())
			t.m_enabled = false;
		m_callback_timer_modified = false;
		m_callback_timer = &t;
		m_callback_timer_expire_time = t.m_expire;
		if (was_enabled && t.m_callback)
			t.m_callback(t.m_param);
		if (!m_callback_timer_modified)
		{
			if (!t.m_temporary)
				t.schedule_next_period();
			else
			{
				timer_list_remove(t);
				reclaim(&t);
			}
		}
	}
	m_callback_timer = nullptr;
}

void scheduler::apply_suspend_changes()
{
	uint32_t changed = 0;
	for (exec_device *e = m_execute_list; e; e = e->m_nextexec)
	{
		changed |= e->m_suspend ^ e->m_nextsuspend;
		e->m_suspend = e->m_nextsuspend;
		e->m_nextsuspend &= ~SUSPEND_REASON_TIMESLICE;
		e->m_eatcycles = e->m_nexteatcycles;
	}
	if (changed)
		rebuild_execute_list();
	else
		m_suspend_changes_pending = false;
}

void scheduler::rebuild_execute_list()
{
	if (m_quantum_list.empty())
		add_quantum(m_max_quantum, attotime::never);
	exec_device **active_tail = &m_execute_list;
	*active_tail = nullptr;
	exec_device *suspend_list = nullptr;
	exec_device **suspend_tail = &suspend_list;
	for (auto &d : m_devices)
	{
		d->m_nextexec = nullptr;
		if (d->m_suspend == 0) { *active_tail = d.get(); active_tail = &d->m_nextexec; }
		else { *suspend_tail = d.get(); suspend_tail = &d->m_nextexec; }
	}
	*active_tail = suspend_list;
}

void scheduler::compute_perfect_interleave()
{
	if (m_devices.empty()) return;
	attoseconds_t smallest = m_devices[0]->minimum_quantum();
	attoseconds_t perfect = ATTOSECONDS_PER_SECOND - 1;
	for (size_t i = 1; i < m_devices.size(); i++)
	{
		const attoseconds_t q = m_devices[i]->minimum_quantum();
		if (q < smallest) { perfect = smallest; smallest = q; }
		else if (q < perfect) perfect = q;
	}
	if (m_quantum_minimum != perfect)
	{
		m_quantum_minimum = perfect;
		for (quantum_slot &q : m_quantum_list) q.actual = std::max(q.requested, m_quantum_minimum);
	}
}

void scheduler::add_quantum(const attotime &quantum, const attotime &duration)
{
	const attotime curtime = time();
	const attotime expire = curtime + duration;
	const attoseconds_t quantum_attos = quantum.attoseconds();
	int insert_after = -1;
	for (size_t i = 0; i < m_quantum_list.size();)
	{
		if (curtime >= m_quantum_list[i].expire)
		{
			m_quantum_list.erase(m_quantum_list.begin() + i);
			continue;
		}
		if (m_quantum_list[i].requested <= quantum_attos)
			insert_after = int(i);
		i++;
	}
	if (insert_after >= 0 && m_quantum_list[insert_after].requested == quantum_attos)
		m_quantum_list[insert_after].expire = std::max(m_quantum_list[insert_after].expire, expire);
	else
	{
		quantum_slot q{std::max(quantum_attos, m_quantum_minimum), quantum_attos, expire};
		m_quantum_list.insert(m_quantum_list.begin() + (insert_after + 1), q);
	}
}

void scheduler::timeslice()
{
	if (!m_execute_list)
		rebuild_execute_list();

	while (!m_quantum_list.empty() && m_basetime >= m_quantum_list.front().expire)
		m_quantum_list.erase(m_quantum_list.begin());

	while (m_timer_list && m_basetime < m_timer_list->m_expire)
	{
		attotime target(m_basetime + attotime(0, m_quantum_list.front().actual));
		if (m_timer_list->m_expire < target)
			target = m_timer_list->m_expire;

		if (m_suspend_changes_pending)
			apply_suspend_changes();

		for (exec_device *e = m_execute_list; e; e = e->m_nextexec)
		{
			if ((e->m_suspend == 0 || e->m_eatcycles) && target.seconds() >= e->m_localtime.seconds())
			{
				attoseconds_t delta = target.attoseconds() - e->m_localtime.attoseconds();
				if (delta < 0 && target.seconds() > e->m_localtime.seconds())
					delta += ATTOSECONDS_PER_SECOND;
				if (delta >= e->m_attoseconds_per_cycle)
				{
					int ran = e->m_cycles_running = int(divu_64x32(uint64_t(delta) >> e->m_divshift, uint32_t(e->m_divisor)));
					if (e->m_suspend == 0)
					{
						e->m_cycles_stolen = 0;
						m_executing = e;
						*e->icountptr = e->m_cycles_running;
						e->run(e->m_cycles_running);
						ran -= *e->icountptr;
						ran -= e->m_cycles_stolen;
					}
					e->m_totalcycles += uint64_t(ran);
					attotime deltatime;
					if (uint64_t(ran) < e->m_cycles_per_second)
						deltatime = attotime(0, e->m_attoseconds_per_cycle * ran);
					else
					{
						uint32_t remainder;
						const int32_t secs = int32_t(divu_64x32_rem(uint64_t(ran), uint32_t(e->m_cycles_per_second), remainder));
						deltatime = attotime(secs, attoseconds_t(uint64_t(remainder) * uint64_t(e->m_attoseconds_per_cycle)));
					}
					e->m_localtime += deltatime;
					if (e->m_localtime < target)
						target = std::max(e->m_localtime, m_basetime);
				}
			}
		}
		m_executing = nullptr;
		m_basetime = target;
	}
	execute_timers();
}

} // namespace msched
