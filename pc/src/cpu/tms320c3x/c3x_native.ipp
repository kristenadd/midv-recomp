// Hand-written routines: C++ in place of routines of the game's program.
//
// Four routines of the games' matrix arithmetic (MATH.ASM in the original source of Cruis'n USA: INITMAT, CPYMAT,
// CPYIMAT, MATRIX_MUL) are written here as C++ and run instead of their recompiled blocks. They are found in the
// program by a hash of their words (native_install; no word of the game is in this file), so they are used in every
// game and revision whose program has the routine unchanged, and nowhere else.
//
// A routine here does what its instructions do, to the bit: the same reads and writes of memory in the same order (also
// the words it leaves on the stack), the same registers afterwards including the repeat registers and the status, the
// same number of instruction cycles. The arithmetic is the core's own (mpyf, addf), called in the instructions' order, so
// that the result and the latched flags are the instructions'. A routine runs here only when all of it fits into what is
// left of the time slice; otherwise the program's own code runs, as before.
//
// Loops (Off Road Challenge's texture loading): a repeat's passes from its first instruction on, as many as there are and
// the time slice has room for; the slice ends at the instruction boundary the interpreter's would, and the program's code
// runs whatever pass does not fit. Their writes to a device (the texture memory) are handed to it in runs of consecutive
// words (bus_t::slow_write_block): written one by one, through the machine's bus, they were most of the loops' time.
//
// native_check: every call is run twice - the program's code first, through the interpreter, then the routine here from
// the same state - and the registers, the cycle count and the memory both wrote are compared (native_mismatch counts
// differences, the first ones are printed; a loop: the routine here first, then the program's code for as many
// cycles). The headless tool: NATIVECHECK=1; NATIVE=0 turns the routines off.
//
// (Included at the end of tms320c3x.cpp, where the handlers' macros are defined; not part of the recompiled program's
// copy of the core.)

#define C3X_NATIVE_HASH_INITMAT 0x3A4571AECC111E35ull
#define C3X_NATIVE_HASH_CPYMAT 0xE497D7538ACC9C03ull
#define C3X_NATIVE_HASH_CPYIMAT 0x5AF60F0B8499CDC1ull
#define C3X_NATIVE_HASH_MATRIX_MUL 0x1B58017E4D970F60ull
#define C3X_NATIVE_HASH_OR_SPAWN 0x59EE00EFF418EC6Dull
#define C3X_NATIVE_HASH_OR_SLEEP2 0x1DFF492D773AFFB2ull
#define C3X_NATIVE_HASH_OR_SLEEP1 0x3E53571474D3B561ull
#define C3X_NATIVE_HASH_OR_UNPACK 0x8FA40AC895620CABull
#define C3X_NATIVE_HASH_OR_PACK 0x960C80B72BD2228Eull
#define C3X_NATIVE_HASH_OR_EXPAND 0xE5DA68E22634CAE4ull
#define C3X_NATIVE_HASH_OR_STRING 0xEFBB5369974899ADull
#define C3X_NATIVE_HASH_EX_LIGHTS 0xCBB06F3A31CE5EC0ull
#define C3X_NATIVE_HASH_EX_ROOT 0x76094DA723ADF625ull

namespace {
struct C3xNativeRoutine { const char *name; uint32_t words; uint64_t hash; int cycles; uint32_t hook = 0; bool loop = false; int out = 0, out_words = 0; };
// (kind 1..: the words of the routine from its first instruction and their FNV-1a hash; the cycles it takes. A loop: the
// hook is `hook` words on, at the first instruction of a repeat's body, `cycles` are one pass of it (1: a single
// instruction repeated, RPTS), and it writes `out_words` words a pass from the address in register `out` on)
const C3xNativeRoutine kNativeRoutines[] = {
	{nullptr, 0, 0, 0},
	{"INITMAT", 17, C3X_NATIVE_HASH_INITMAT, 17},
	{"CPYMAT", 12, C3X_NATIVE_HASH_CPYMAT, 25},
	{"CPYIMAT", 23, C3X_NATIVE_HASH_CPYIMAT, 26},
	{"MATRIX_MUL", 29, C3X_NATIVE_HASH_MATRIX_MUL, 32},
	// Off Road Challenge (1.63): three routines of its process system - a new process taken from the free list, and the
	// two that put the running process to sleep with its place to go on at (the cycles: the most the routine can take)
	{"process: new", 31, C3X_NATIVE_HASH_OR_SPAWN, 32},
	{"process: sleep", 5, C3X_NATIVE_HASH_OR_SLEEP2, 5},
	{"process: sleep (first)", 5, C3X_NATIVE_HASH_OR_SLEEP1, 5},
	// Off Road Challenge (1.63): the two loops that write a track's textures - a word of the unpacked data as two texels,
	// and two bytes of the decoded data as one texel (the words hashed: from the loop's set-up to the body's end)
	{"textures: unpack (loop)", 16, C3X_NATIVE_HASH_OR_UNPACK, 5, 11, true, TMR_AR1, 2},
	{"textures: pack (loop)", 12, C3X_NATIVE_HASH_OR_PACK, 4, 8, true, TMR_AR3, 1},
	// ...and the repeated single instructions that fill their buffers: the run-length expander's copy and fill, the
	// dictionary decoder's two copies of a string
	{"textures: expand, copy (loop)", 25, C3X_NATIVE_HASH_OR_EXPAND, 1, 12, true, TMR_AR0, 1},
	{"textures: expand, fill (loop)", 25, C3X_NATIVE_HASH_OR_EXPAND, 1, 21, true, TMR_AR0, 1},
	{"textures: decode, string (loop)", 16, C3X_NATIVE_HASH_OR_STRING, 1, 6, true, TMR_AR7, 1},
	{"textures: decode, string 2 (loop)", 16, C3X_NATIVE_HASH_OR_STRING, 1, 13, true, TMR_AR7, 1},
	// Cruis'n Exotica (2.4): the lamps near an object - its distance from each object of a list (native_ex_lights; the
	// cycles: the most a pass can take)
	{"lamps near an object", 46, C3X_NATIVE_HASH_EX_LIGHTS, 110},
	// (the interrupt's copy of the picture's words to the Zeus: native_ex_fifo)
	{"words to the Zeus (loop)", 4, 0xB31B983C496B0B0Bull, 2, 2, true},
};
constexpr int kNativeKinds = int(sizeof(kNativeRoutines) / sizeof(kNativeRoutines[0]));
}

#define NPUSH(v)    WMEM(++IREG(TMR_SP), (v))
#define NPOP()      RMEM(IREG(TMR_SP)--)

uint64_t tms320c3x_device::native_hash(uint32_t at, uint32_t words)
{
	uint64_t h = 1469598103934665603ull;
	for (uint32_t i = 0; i < words; i++)
	{
		const uint32_t *page = m_bus->rpage[(at + i) >> PAGE_SHIFT];
		if (!page) return 0;
		uint32_t w = page[(at + i) & (PAGE_WORDS - 1)];
		for (int b = 0; b < 4; b++) { h ^= w & 0xff; h *= 1099511628211ull; w >>= 8; }
	}
	return h;
}

// Looks for the routines in the program RAM and puts each one found on a hook of its own (from kNativeFirst on; the
// machine's hooks are below). Called by the machine after it has set its hooks, before refresh_hooks().
int tms320c3x_device::native_install()
{
	int found = 0;
	for (int i = kNativeFirst; i < kHooks; i++) { hook_pc[i] = ~0u; native_kind[i] = 0; }
	if (!native_enabled) return 0;
	for (int kind = 1; kind < kNativeKinds && kNativeFirst + found < kHooks; kind++)
	{
		if (!((native_kinds >> kind) & 1)) continue;
		const C3xNativeRoutine &r = kNativeRoutines[kind];
		for (uint32_t a = 0x40; a + r.words < kJitSpan; a++)
		{
			if (native_hash(a, r.words) != r.hash) continue;
			if (kind == 14 && native_hash(RMEM(a + 0x20) & 0xffffff, 46) != C3X_NATIVE_HASH_EX_ROOT) continue;   // (the square root it calls)
			bool hooked = false;
			for (uint32_t h : hook_pc) hooked |= h == a + r.hook;
			if (hooked) break;   // (the machine has a hook of its own there: its hook stays)
			hook_pc[kNativeFirst + found] = a + r.hook;
			native_kind[kNativeFirst + found] = uint8_t(kind);
			found++;
			break;
		}
	}
	return found;
}

// INITMAT: the matrix at AR0 becomes the identity. (POP BK / PUSH R0 / PUSHF R0 / LDF 1.0,R0 / STF R0 to 0, 4, 8 /
// LDF 0,R0 / STF R0 to 1, 2, 3, 5, 6 / BUD BK / STF R0 to 7 / POPF R0 / POP R0)
void tms320c3x_device::native_initmat()
{
	const uint32_t back = NPOP();
	IREG(TMR_BK) = back;
	update_special(TMR_BK);
	NPUSH(IREG(TMR_R0));
	NPUSH(FP2LONG(TMR_R0));
	const uint32_t m = IREG(TMR_AR0);
	const uint32_t one = 0x00000000u, zero = 0x80000000u;   // (1.0 and 0.0 as a float in memory: exponent 0 and -128)
	WMEM(m, one); WMEM(m + 4, one); WMEM(m + 8, one);
	WMEM(m + 1, zero); WMEM(m + 2, zero); WMEM(m + 3, zero); WMEM(m + 5, zero); WMEM(m + 6, zero); WMEM(m + 7, zero);
	const uint32_t f = NPOP();
	LONG2FP(TMR_R0, f);
	const uint32_t i = NPOP();
	IREG(TMR_R0) = i;
	CLR_NZVUF();
	OR_NZ(i);
	m_pc = back;
}

// CPYMAT: the matrix at R2 copied to AR2. (PUSH AR0 / PUSH R0 / PUSHF R0 / LDI R2,AR0 / LDF *AR0++,R0 / RPTS 7 /
// LDF *AR0++,R0 || STF R0,*AR2++ / STF R0,*AR2--(8) / POPF R0 / POP R0 / POP AR0 / RETS)
void tms320c3x_device::native_cpymat(uint32_t entry)
{
	NPUSH(IREG(TMR_AR0));
	NPUSH(IREG(TMR_R0));
	NPUSH(FP2LONG(TMR_R0));
	const uint32_t s = IREG(TMR_R2), d = IREG(TMR_AR2);
	uint32_t w = RMEM(s);
	for (uint32_t k = 0; k < 8; k++)
	{
		const uint32_t before = w;
		w = RMEM(s + 1 + k);
		WMEM(d + k, before);
	}
	WMEM(d + 8, w);
	// (what the repeat leaves: its counter run out, its block the one instruction)
	IREG(TMR_RS) = IREG(TMR_RE) = entry + 6;
	IREG(TMR_RC) = 0xffffffffu;
	const uint32_t f = NPOP();
	LONG2FP(TMR_R0, f);
	const uint32_t i = NPOP();
	IREG(TMR_R0) = i;
	CLR_NZVUF();
	OR_NZ(i);
	IREG(TMR_AR0) = NPOP();
	m_pc = NPOP();
}

// CPYIMAT: the matrix at R2 copied to AR2 with rows and columns exchanged. (PUSH R0 / PUSHF R0 / PUSH AR0 / LDI R2,AR0 /
// thirteen loads and stores in the routine's own order / POP AR0 / POPF R0 / POP R0 / RETS)
void tms320c3x_device::native_cpyimat()
{
	NPUSH(IREG(TMR_R0));
	NPUSH(FP2LONG(TMR_R0));
	NPUSH(IREG(TMR_AR0));
	const uint32_t s = IREG(TMR_R2), d = IREG(TMR_AR2);
	uint32_t w = RMEM(s), before;
	before = w; w = RMEM(s + 3); WMEM(d, before);
	WMEM(d + 1, w);
	w = RMEM(s + 6);
	before = w; w = RMEM(s + 1); WMEM(d + 2, before);
	WMEM(d + 3, w);
	w = RMEM(s + 4); WMEM(d + 4, w);
	w = RMEM(s + 7);
	before = w; w = RMEM(s + 2); WMEM(d + 5, before);
	WMEM(d + 6, w);
	w = RMEM(s + 5); WMEM(d + 7, w);
	w = RMEM(s + 8); WMEM(d + 8, w);
	IREG(TMR_AR0) = NPOP();
	const uint32_t f = NPOP();
	LONG2FP(TMR_R0, f);
	const uint32_t i = NPOP();
	IREG(TMR_R0) = i;
	CLR_NZVUF();
	OR_NZ(i);
	m_pc = NPOP();
}

// MATRIX_MUL: the vector at AR2 times the 3 x 3 matrix at R2, to the vector at R3 (which may be the source). The
// products and sums in the routine's order, each with the core's arithmetic.
void tms320c3x_device::native_matrix_mul()
{
	NPUSH(IREG(TMR_R0));
	NPUSH(FP2LONG(TMR_R0));
	NPUSH(IREG(TMR_AR1));
	const uint32_t m = IREG(TMR_R2), v = IREG(TMR_AR2);
	NPUSH(IREG(TMR_R2));
	NPUSH(FP2LONG(TMR_R2));
	// a product of two floats in memory into a register (MPYF3 with two memory operands)
	auto product = [&](int dreg, uint32_t a, uint32_t b) {
		const uint32_t x = RMEM(a), y = RMEM(b);
		LONG2FP(TMR_TEMP1, x);
		LONG2FP(TMR_TEMP2, y);
		mpyf(m_r[dreg], m_r[TMR_TEMP1], m_r[TMR_TEMP2]);
	};
	// MPYF3 a,b,R0 || ADDF3 R2,R0,R2: the product next to the sum of what the registers held before
	auto product_and_sum = [&](uint32_t a, uint32_t b) {
		product(TMR_TEMP3, a, b);
		addf(m_r[TMR_R2], m_r[TMR_R2], m_r[TMR_R0]);
		m_r[TMR_R0] = m_r[TMR_TEMP3];
	};
	product(TMR_R0, m, v);
	product(TMR_R2, m + 1, v + 1);
	product_and_sum(m + 2, v + 2);
	product_and_sum(m + 3, v);
	NPUSH(FP2LONG(TMR_R2));
	product(TMR_R2, m + 4, v + 1);
	product_and_sum(m + 5, v + 2);
	product_and_sum(m + 6, v);
	NPUSH(FP2LONG(TMR_R2));
	product(TMR_R2, m + 8, v + 2);
	product_and_sum(m + 7, v + 1);
	const uint32_t d = IREG(TMR_R3);
	addf(m_r[TMR_R0], m_r[TMR_R0], m_r[TMR_R2]);
	uint32_t f = NPOP();
	LONG2FP(TMR_R2, f);
	WMEM(d + 2, FP2LONG(TMR_R0));
	f = NPOP();
	LONG2FP(TMR_R0, f);
	WMEM(d + 1, FP2LONG(TMR_R2));
	WMEM(d, FP2LONG(TMR_R0));
	f = NPOP();
	LONG2FP(TMR_R2, f);
	IREG(TMR_R2) = NPOP();
	IREG(TMR_AR1) = NPOP();
	f = NPOP();
	LONG2FP(TMR_R0, f);
	const uint32_t i = NPOP();
	IREG(TMR_R0) = i;
	CLR_NZVUF();
	OR_NZ(i);
	m_pc = NPOP();
}

// Off Road Challenge: a new process. The free list's first block (its head is a variable the routine's first instruction
// names) is taken off it and put in front of the list of running ones, and its words are set: where it starts (AR2),
// its argument (R2), the rest zero, four of them as floats. R0 is the block and the carry is clear - or there is no
// free block: carry set. (LDI (free),R0 / BEQ none / LDI R0,AR0 / LDI *AR0,R0 / STI R0,(free) / LDI (running),R0 /
// STI R0,*AR0 / STI AR0,(running) / LDI 0,R0 / thirteen STI / LDF 0,R0 / four STF / LDI AR0,R0 / ANDN 1,ST / RETS;
// none: OR 1,ST / RETS.) Returns the cycles taken. The variables' addresses are read from the instructions.
int tms320c3x_device::native_or_spawn(uint32_t entry)
{
	const uint32_t dp = (IREG(TMR_DP) & 0xff) << 16;
	const uint32_t free_list = dp | (RMEM(entry) & 0xffff), running = dp | (RMEM(entry + 5) & 0xffff);
	uint32_t v = RMEM(free_list);
	IREG(TMR_R0) = v;
	CLR_NZVUF();
	OR_NZ(v);
	if (v == 0)
	{
		IREG(TMR_ST) |= 1;
		update_special(TMR_ST);
		m_pc = NPOP();
		return 10;
	}
	const uint32_t p = v;
	IREG(TMR_AR0) = p;
	v = RMEM(p);
	WMEM(free_list, v);
	v = RMEM(running);
	WMEM(p, v);
	WMEM(running, p);
	WMEM(p + 4, 0);
	WMEM(p + 1, IREG(TMR_AR2));
	WMEM(p + 5, IREG(TMR_AR2));
	WMEM(p + 3, IREG(TMR_R2));
	for (uint32_t k : {0xEu, 0xFu, 0x10u, 0x11u, 6u, 7u, 8u, 9u}) WMEM(p + k, 0);
	m_r[TMR_R0].set_mantissa(0);
	m_r[TMR_R0].set_exponent(-128);
	for (uint32_t k = 0xA; k <= 0xD; k++) WMEM(p + k, FP2LONG(TMR_R0));
	IREG(TMR_R0) = p;
	CLR_NZVUF();
	OR_NZ(p);
	IREG(TMR_ST) &= ~1;
	update_special(TMR_ST);
	m_pc = NPOP();
	return 32;
}

// Off Road Challenge: the running process sleeps. (POP R0 / BUD R0 / LDI (process),AR0 / STI R2,*+AR0(4) /
// STI AR2,*+AR0(slot).) The caller's return address is where the caller's caller goes on - the routine leaves by it -
// and the process block gets the time to sleep (R2) and the place to go on at (AR2), in word 2 or word 1.
int tms320c3x_device::native_or_sleep(uint32_t entry, uint32_t slot)
{
	const uint32_t dp = (IREG(TMR_DP) & 0xff) << 16;
	const uint32_t back = NPOP();
	IREG(TMR_R0) = back;
	CLR_NZVUF();
	OR_NZ(back);
	const uint32_t p = RMEM(dp | (RMEM(entry + 2) & 0xffff));
	IREG(TMR_AR0) = p;
	WMEM(p + 4, IREG(TMR_R2));
	WMEM(p + slot, IREG(TMR_AR2));
	m_pc = back;
	return 5;
}

// A write of a hand-written loop: to a page with a fast write pointer at once, to another (a device's) together with
// the next ones to the addresses after it, through the bus's slow_write_block. A read of the page the waiting writes
// are for hands them on first. (The order of the device's writes is the program's; nothing else runs in between.)
void tms320c3x_device::native_flush(NativeWrites &r)
{
	if (!r.n) return;
	m_bus->slow_write_block(m_bus->ctx, r.at, r.w, r.n);
	const uint32_t page = r.at >> PAGE_SHIFT;
	if (m_jit_codepage[page]) { m_jit_pagegen[page] += r.n; if (m_jit_pagegen[page] == 0) m_jit_pagegen[page] = 1; }
	r.n = 0;
}

void tms320c3x_device::native_put(NativeWrites &r, uint32_t addr, uint32_t v)
{
	addr &= 0xffffff;
	if (r.n && (addr != r.at + r.n || r.n == 256 || ((addr ^ r.at) >> PAGE_SHIFT) != 0)) native_flush(r);
	if (m_bus->wpage[addr >> PAGE_SHIFT] || !m_bus->slow_write_block) { WMEM(addr, v); return; }
	if (!r.n) r.at = addr;
	r.w[r.n++] = v;
}

uint32_t tms320c3x_device::native_get(NativeWrites &r, uint32_t addr)
{
	if (r.n && ((addr & 0xffffff) >> PAGE_SHIFT) == (r.at >> PAGE_SHIFT)) native_flush(r);
	return RMEM(addr);
}

// Off Road Challenge: the repeat block that writes a word of the unpacked textures as two texels, as many passes of it
// as there are and the time slice has room for (5 cycles each). (STI R0,*AR1++ / LDI *AR0,R5 / LSH -16,R0 /
// LDI *AR0++,R0 || STI R0,*AR1++ / LDI *AR0,R5.) The program counter is left where the interpreter's would be: after
// the block when the slice ends there, at its beginning when the next pass does not fit (the program's code runs the
// rest), after the block with the repeat mode ended when the count has run out. Returns the cycles taken.
int tms320c3x_device::native_or_unpack(uint32_t entry)
{
	uint32_t r0 = IREG(TMR_R0), r5 = IREG(TMR_R5), ar0 = IREG(TMR_AR0), ar1 = IREG(TMR_AR1), c = 0;
	int used = 0;
	NativeWrites out;
	for (;;)
	{
		native_put(out, ar1++, r0);
		c = (r0 >> 15) & 1;
		r0 >>= 16;
		const uint32_t next = native_get(out, ar0++);
		native_put(out, ar1++, r0);
		r0 = next;
		r5 = native_get(out, ar0);
		used += 5;
		m_pc = entry + 5;
		if (m_icount - used <= 0) break;
		if (int32_t(--IREG(TMR_RC)) < 0) { IREG(TMR_ST) &= ~RMFLAG; break; }
		m_pc = entry;
		if (m_icount - used < 5) break;
	}
	native_flush(out);
	IREG(TMR_R0) = r0;
	IREG(TMR_R5) = r5;
	IREG(TMR_AR0) = ar0;
	IREG(TMR_AR1) = ar1;
	CLR_NZCVUF();
	OR_NZ(r5);
	IREG(TMR_ST) |= c;
	return used;
}

// Off Road Challenge: the repeat block that puts two bytes of the decoded textures together into a texel, as many
// passes as there are and fit (4 cycles each; see native_or_unpack). (LDI *AR4++,R0 || STI R0,*AR3++ /
// LDI *AR4++,R1 / LSH 8,R1 / OR R1,R0.)
int tms320c3x_device::native_or_pack(uint32_t entry)
{
	uint32_t r0 = IREG(TMR_R0), r1 = IREG(TMR_R1), ar3 = IREG(TMR_AR3), ar4 = IREG(TMR_AR4), c = 0;
	int used = 0;
	NativeWrites out;
	for (;;)
	{
		const uint32_t lo = native_get(out, ar4++);
		native_put(out, ar3++, r0);
		r1 = native_get(out, ar4++);
		c = (r1 >> 24) & 1;
		r1 <<= 8;
		r0 = lo | r1;
		used += 4;
		m_pc = entry + 4;
		if (m_icount - used <= 0) break;
		if (int32_t(--IREG(TMR_RC)) < 0) { IREG(TMR_ST) &= ~RMFLAG; break; }
		m_pc = entry;
		if (m_icount - used < 4) break;
	}
	native_flush(out);
	IREG(TMR_R0) = r0;
	IREG(TMR_R1) = r1;
	IREG(TMR_AR3) = ar3;
	IREG(TMR_AR4) = ar4;
	CLR_NZCVUF();
	OR_NZ(r0);
	IREG(TMR_ST) |= c;
	return used;
}

// A repeated single instruction (RPTS), as many passes as there are and the time slice has room for (1 cycle each):
// `pass` is the instruction. At the end of the repeat what the run loop does there: the repeat mode and the delay it
// put on interrupts end.
template <class Pass> int tms320c3x_device::native_rpts(uint32_t entry, Pass pass)
{
	int used = 0;
	for (;;)
	{
		pass();
		used++;
		m_pc = entry + 1;
		if (m_icount - used <= 0) break;
		if (int32_t(--IREG(TMR_RC)) < 0)
		{
			IREG(TMR_ST) &= ~RMFLAG;
			if (m_delayed) { m_delayed = false; if (m_irq_pending) { m_irq_pending = false; check_irqs(); } }
			break;
		}
		m_pc = entry;
	}
	return used;
}

// A loop's passes (the kinds marked loop); the cycles taken.
int tms320c3x_device::native_loop(int kind, uint32_t entry)
{
	NativeWrites out;
	int used = 0;
	switch (kind)
	{
	case 8: return native_or_unpack(entry);
	case 9: return native_or_pack(entry);
	case 10:   // LDI *++AR2(1),R0 || STI R0,*AR0++(1)
	case 11:   // STI R0,*AR0++(1)
	{
		uint32_t r0 = IREG(TMR_R0), ar2 = IREG(TMR_AR2), ar0 = IREG(TMR_AR0);
		if (kind == 10) used = native_rpts(entry, [&] { const uint32_t v = native_get(out, ++ar2); native_put(out, ar0++, r0); r0 = v; });
		else used = native_rpts(entry, [&] { native_put(out, ar0++, r0); });
		native_flush(out);
		IREG(TMR_R0) = r0; IREG(TMR_AR2) = ar2; IREG(TMR_AR0) = ar0;
		return used;
	}
	case 12:
	case 13:   // LDI *AR4++(1),R0 || STI R0,*AR7++(1)
	{
		uint32_t r0 = IREG(TMR_R0), ar4 = IREG(TMR_AR4), ar7 = IREG(TMR_AR7);
		used = native_rpts(entry, [&] { const uint32_t v = native_get(out, ar4++); native_put(out, ar7++, r0); r0 = v; });
		native_flush(out);
		IREG(TMR_R0) = r0; IREG(TMR_AR4) = ar4; IREG(TMR_AR7) = ar7;
		return used;
	}
	}
	return 0;
}

// A loop's check (native_check): the routine here first, then the program's code from the same state for as many
// cycles, and the two compared - the registers, the program counter and the memory the loop writes.
bool tms320c3x_device::native_loop_checked(int kind, uint32_t entry)
{
	const C3xNativeRoutine &r = kNativeRoutines[kind];
	const uint32_t out = IREG(r.out);
	// (at most as many passes as the slice has room for, each writing one or two words)
	const uint32_t words = (std::min(uint32_t(m_icount / r.cycles), IREG(TMR_RC) + 1u) + 1) * uint32_t(r.out_words);
	std::vector<uint32_t> mem0(words), mem1(words);
	for (uint32_t k = 0; k < words; k++) mem0[k] = RMEM(out + k);
	tmsreg regs0[36], regs1[36];
	std::copy(std::begin(m_r), std::end(m_r), regs0);
	const int icount0 = m_icount;
	const bool delayed0 = m_delayed, pending0 = m_irq_pending;
	m_icount -= native_loop(kind, entry);
	std::copy(std::begin(m_r), std::end(m_r), regs1);
	const bool delayed1 = m_delayed, pending1 = m_irq_pending;
	for (uint32_t k = 0; k < words; k++) mem1[k] = RMEM(out + k);
	const int icount1 = m_icount;
	const uint32_t pc1 = m_pc;
	// the program's code, from the same state, for the same cycles (the run loop's step at the block's end included)
	std::copy(regs0, regs0 + 36, std::begin(m_r));
	for (uint32_t k = 0; k < words; k++) WMEM(out + k, mem0[k]);
	m_icount = icount0;
	m_pc = entry;
	m_delayed = delayed0;
	m_irq_pending = pending0;
	const uint64_t delay_slots0 = jit_interp[5];
	while (m_icount > icount1 || ((IREG(TMR_ST) & RMFLAG) && m_pc == IREG(TMR_RE) + 1 && m_icount > 0))
	{
		if ((IREG(TMR_ST) & RMFLAG) && m_pc == IREG(TMR_RE) + 1)
		{
			if (int32_t(--IREG(TMR_RC)) >= 0) m_pc = IREG(TMR_RS);
			else { IREG(TMR_ST) &= ~RMFLAG; if (m_delayed) { m_delayed = false; if (m_irq_pending) { m_irq_pending = false; check_irqs(); } } }
			continue;
		}
		execute_one();
	}
	jit_interp[5] = delay_slots0;
	bool same = m_pc == pc1 && m_icount == icount1 && m_delayed == delayed1 && m_irq_pending == pending1;
	for (int k = 0; k < TMR_R8 && same; k++) same = m_r[k].i32[0] == regs1[k].i32[0] && (k >= 8 || m_r[k].i32[1] == regs1[k].i32[1]);
	uint32_t bad = ~0u;
	for (uint32_t k = 0; k < words && bad == ~0u; k++) if (RMEM(out + k) != mem1[k]) bad = k;
	same &= bad == ~0u;
	if (!same && native_mismatch++ < 8)
	{
		std::fprintf(stderr, "NATIVE %s at %06X differs from the program's code: pc %06X / %06X, cycles %d / %d\n", r.name, entry, pc1, m_pc, icount0 - icount1, icount0 - m_icount);
		for (int k = 0; k < TMR_R8; k++)
			if (m_r[k].i32[0] != regs1[k].i32[0] || (k < 8 && m_r[k].i32[1] != regs1[k].i32[1]))
				std::fprintf(stderr, "  register %d: %08X.%02X here, %08X.%02X the program's\n", k, regs1[k].i32[0], regs1[k].i32[1] & 0xff, m_r[k].i32[0], m_r[k].i32[1] & 0xff);
		if (bad != ~0u) std::fprintf(stderr, "  memory %06X: %08X here, %08X the program's\n", out + bad, mem1[bad], RMEM(out + bad));
	}
	return true;
}

// Cruis'n Exotica: how much the lamps of a list light an object. For every object of the list whose word 0Eh names it a
// lamp (type E00h: fixed values; Exxh: its reach in the low five bits, its strength in the next three) the distance to
// the object at AR4, less that one's own radius, times the lamp's reach: below 1 the rest times the strength is added to
// R7. On track 60 over 600 passes a picture, a square root of five Newton steps in each: a fifth of its heaviest pictures' work.
//
// The root is taken only where it counts: where the lamp is near, and for the last pass, whose values stay in the
// registers and on the stack. For the others it is enough that the square of the product is clearly above 1.
// Whole passes, as many as there are and the time slice has room for; the cycles taken.
#include "c3x_fastfp.h"

int tms320c3x_device::native_ex_lights(uint32_t entry)
{
	struct F { int32_t m; int x; };
	auto put = [&](int r, const F &f) { m_r[r].set_mantissa(f.m); m_r[r].set_exponent(int8_t(f.x)); };
	auto get = [&](int r) { return F{m_r[r].mantissa(), m_r[r].exponent()}; };
	// (the unusual cases by the handlers, which also latch LV and LUF; the other flags are the last instruction's)
	auto mul = [&](F a, F b) {
		F d;
		if (__builtin_expect(c3x_fastfp::mul(a.m, a.x, b.m, b.x, d.m, d.x), 1)) return d;
		put(TMR_TEMP1, a); put(TMR_TEMP2, b); mpyf(m_r[TMR_TEMP3], m_r[TMR_TEMP1], m_r[TMR_TEMP2]); return get(TMR_TEMP3);
	};
	auto add = [&](F a, F b) {
		F d;
		if (__builtin_expect(c3x_fastfp::add<false>(a.m, a.x, b.m, b.x, d.m, d.x), 1)) return d;
		put(TMR_TEMP1, a); put(TMR_TEMP2, b); addf(m_r[TMR_TEMP3], m_r[TMR_TEMP1], m_r[TMR_TEMP2]); return get(TMR_TEMP3);
	};
	auto sub = [&](F a, F b) {
		F d;
		if (__builtin_expect(c3x_fastfp::add<true>(a.m, a.x, b.m, b.x, d.m, d.x), 1)) return d;
		put(TMR_TEMP1, a); put(TMR_TEMP2, b); subf(m_r[TMR_TEMP3], m_r[TMR_TEMP1], m_r[TMR_TEMP2]); return get(TMR_TEMP3);
	};
	auto mem = [&](uint32_t a) { const uint32_t w = RMEM(a); return F{int32_t(w << 8), int32_t(w) >> 24}; };
	auto imm = [&](uint32_t op) { const uint16_t v = uint16_t(op); return v == 0x8000 ? F{0, -128} : F{int32_t(uint32_t(v) << 20), int16_t(v) >> 12}; };
	auto real = [&](uint32_t i) { m_r[TMR_TEMP1].set_mantissa(int32_t(i)); int2float(m_r[TMR_TEMP1]); return get(TMR_TEMP1); };
	auto value = [](const F &f) { return std::ldexp(float(uint32_t(f.m) ^ 0x80000000u) / 2147483648.0f - (f.m < 0 ? 2.0f : 0.0f), f.x); };
	auto word = [](const F &f) { return (uint32_t(f.x) << 24) | (uint32_t(f.m) >> 8); };
	const F one{0, 0}, one_half{0x40000000, 0}, quarter{0, -2};
	// the program's 0094CE: v times its reciprocal square root. guess: the word the root starts from
	auto guess = [&](const F &v) { return uint32_t(-(int32_t(word(mul(v, F{0, 1}))) >> 25)); };
	auto root = [&](const F &v) {
		const F q = mul(mul(v, F{0, 1}), quarter);
		F r{0, int8_t(guess(v))};
		for (int i = 0; i < 5; i++)
		{
			r = mul(r, sub(one_half, mul(mul(r, r), q)));
			if (r.m < 0x7fffff80) r.m = int32_t((uint32_t(r.m) + 0x80) & 0xffffff00);
			else { put(TMR_TEMP1, r); RND(TMR_TEMP1); r = get(TMR_TEMP1); }
		}
		return mul(v, r);
	};

	const uint32_t at = IREG(TMR_AR4);
	const F ox = mem(at + 1), oy = mem(at + 2), oz = mem(at + 3);
	const F radius = real(RMEM(at + 0x15)), radius2 = mul(radius, radius);
	const F scale = mem(((IREG(TMR_DP) & 0xff) << 16) | (RMEM(entry + 0x22) & 0xffff));
	const F fixed6 = imm(RMEM(entry + 0xF)), fixed5 = imm(RMEM(entry + 0x10)), step6 = imm(RMEM(entry + 0xD));
	const float scale_value = value(scale);

	uint32_t p = IREG(TMR_AR0), r6 = IREG(TMR_R6), c = IREG(TMR_ST) & CFLAG;
	F f5 = get(TMR_R5), f6 = get(TMR_R6), f7 = get(TMR_R7), v{}, v5{}, full{};
	uint32_t r5 = uint32_t(f5.m);
	bool any = false, any_full = false, have = false;   // (a pass that called the root; one whose root was taken in full; the last one's result is known)
	F last0{}, last2{};
	int used = 0;
	do
	{
		used += 5;
		bool lamp = true;
		if (r6 == 0xE00) { f6 = fixed6; f5 = fixed5; c = 0; used += 2; }
		else if ((r6 & 0xF00) != 0xE00) { r5 = r6 & 0xF00; f5.m = int32_t(r5); c = r5 < 0xE00; used += 4; lamp = false; }
		else
		{
			f5 = real(0x20 - (r6 & 0x1F));
			c = (r6 >> 4) & 1;
			f6 = mul(real((r6 >> 5) & 7), step6);
			used += 13;
		}
		if (lamp)
		{
			F d = sub(mem(p + 1), ox);
			v = mul(d, d);
			d = sub(mem(p + 2), oy);
			v = add(v, mul(d, d));
			d = sub(mem(p + 3), oz);
			v = sub(add(v, mul(d, d)), radius2);
			if (v.m < 0) v = F{0, -128};
			v5 = f5;
			any = true;
			have = false;
			used += 15 + 4 + 1 + 4 + 5;   // (up to the call, the call, LDF, RETSLE taken or the root's 44 more; four more and BGT)
			bool near = true;
			if (v.x != -128)
			{
				used += 44;
				any_full = true;
				full = v;
				c = (guess(v) >> 8) & 1;
				if (v.x > -30 && v.x < 60)
				{
					const float reach = scale_value * value(f5);
					near = !(value(v) * reach * reach > 1.01f && reach > 0.0f);
				}
			}
			if (near)
			{
				last0 = v.x == -128 ? v : root(v);
				last2 = mul(mul(last0, scale), f5);
				have = true;
				const F over = sub(last2, one);
				near = over.m < 0 || over.x == -128;
				if (near) { last2 = mul(sub(one, last2), f6); f7 = add(f7, last2); }
			}
			used += 3;   // (the three instructions, or the branch over them)
		}
		const uint32_t next = RMEM(p + 0x1B);
		p = next;
		r6 = RMEM(p + 0xE) & 0xFFF;
		f6.m = int32_t(r6);
		used += 5;
	} while (p != 0 && m_icount - used >= 110);

	if (any)
	{
		if (!have) { last0 = root(v); last2 = mul(mul(last0, scale), v5); }
		put(TMR_R0, last0);
		put(TMR_R2, last2);
		put(TMR_R3, radius2);
		const uint32_t sp = IREG(TMR_SP);
		WMEM(sp + 1, entry + 0x21);
		if (any_full)
		{
			WMEM(sp + 2, IREG(TMR_R1));
			WMEM(sp + 3, FP2LONG(TMR_R1));
			WMEM(sp + 4, uint32_t(full.m));
			WMEM(sp + 5, word(full));
			WMEM(sp + 6, guess(full) << 24);
		}
	}
	put(TMR_R5, f5);
	put(TMR_R6, f6);
	put(TMR_R7, f7);
	IREG(TMR_R0) = p;
	IREG(TMR_AR0) = p;
	CLR_NZCVUF();
	OR_NZ(r6);
	IREG(TMR_ST) |= c;
	m_pc = p ? entry : entry + 0x2E;
	return used;
}

// Cruis'n Exotica: the repeat block that copies the picture's words from their ring in memory to the Zeus, 6,000 a
// picture on track 60. (LDI *AR0++(1)%,R0 / STI R0,*+AR6(8); 2 cycles a pass.) The machine takes as many words at once as do
// nothing but wait in its queue (on_fifo_words); any other - a register's value, the first after an interrupt - is
// written as the program writes it, at its own cycle. Where the slice or the repeat ends: see native_or_unpack.
void tms320c3x_device::native_ex_fifo(uint32_t entry)
{
	for (;;)
	{
		const uint32_t ar = IREG(TMR_AR0), at = ar & 0xffffff, in = ar & m_bkmask, bk = IREG(TMR_BK);
		const uint32_t *page = m_bus->rpage[at >> PAGE_SHIFT];
		uint32_t n = std::min(uint32_t(m_icount) / 2, int32_t(IREG(TMR_RC)) < 0 ? 1u : IREG(TMR_RC) + 1);
		n = std::min(n, PAGE_WORDS - (at & (PAGE_WORDS - 1)));
		n = in < bk ? std::min(n, bk - in) : 1;
		uint32_t v = 0, done = page && n > 1 ? on_fifo_words(page + (at & (PAGE_WORDS - 1)), n) : 0;
		const bool one = done == 0;
		if (one) { v = RMEM(at); done = 1; }
		else v = page[(at & (PAGE_WORDS - 1)) + done - 1];
		uint32_t next = in + done;
		if (next >= bk) next -= bk;
		IREG(TMR_AR0) = (ar & ~m_bkmask) | (next & m_bkmask);
		IREG(TMR_R0) = v;
		CLR_NZVUF();
		OR_NZ(v);
		IREG(TMR_RC) -= done - 1;
		m_icount -= int(done) * 2;
		m_pc = entry + 2;
		if (one) { WMEM(fifo_addr, v); if (m_pc != entry + 2) return; }
		else on_fifo_last();
		if (m_icount <= 0) return;
		if (int32_t(--IREG(TMR_RC)) < 0) { IREG(TMR_ST) &= ~RMFLAG; return; }
		m_pc = entry;
		if (m_icount < 2) return;
	}
}

// The lamps' check (native_check): the routine first, then the program's code from the same state for as many cycles.
void tms320c3x_device::native_ex_lights_checked(uint32_t entry)
{
	tmsreg regs0[36], regs1[36];
	uint32_t stack0[8], stack1[8];
	const uint32_t sp = IREG(TMR_SP);
	std::copy(std::begin(m_r), std::end(m_r), regs0);
	for (uint32_t k = 0; k < 8; k++) stack0[k] = RMEM(sp + k);
	const int icount0 = m_icount, icount1 = icount0 - native_ex_lights(entry);
	std::copy(std::begin(m_r), std::end(m_r), regs1);
	for (uint32_t k = 0; k < 8; k++) { stack1[k] = RMEM(sp + k); WMEM(sp + k, stack0[k]); }
	const uint32_t pc1 = m_pc;
	std::copy(regs0, regs0 + 36, std::begin(m_r));
	m_icount = icount0;
	m_pc = entry;
	const uint64_t delay_slots0 = jit_interp[5];
	while (m_icount > icount1) execute_one();
	jit_interp[5] = delay_slots0;
	bool same = m_pc == pc1 && m_icount == icount1;
	for (int k = 0; k < TMR_R8 && same; k++) same = m_r[k].i32[0] == regs1[k].i32[0] && (k >= 8 || m_r[k].exponent() == regs1[k].exponent());
	for (uint32_t k = 0; k < 8 && same; k++) same = RMEM(sp + k) == stack1[k];
	if (same || native_mismatch++ >= 8) return;
	std::fprintf(stderr, "NATIVE lamps at %06X differs from the program's code: pc %06X / %06X, cycles %d / %d\n", entry, pc1, m_pc, icount0 - icount1, icount0 - m_icount);
	for (int k = 0; k < TMR_R8; k++)
		if (m_r[k].i32[0] != regs1[k].i32[0] || (k < 8 && m_r[k].exponent() != regs1[k].exponent()))
			std::fprintf(stderr, "  register %d: %08X.%02X here, %08X.%02X the program's\n", k, regs1[k].i32[0], regs1[k].i32[1] & 0xff, m_r[k].i32[0], m_r[k].i32[1] & 0xff);
	for (uint32_t k = 0; k < 8; k++) if (RMEM(sp + k) != stack1[k]) std::fprintf(stderr, "  stack +%u: %08X here, %08X the program's\n", k, stack1[k], RMEM(sp + k));
}

// The routine at the hooked address the program counter is at. false: not run here (it does not fit into the time
// slice, or the processor is in a state the routines here do not expect) - the program's code runs.
bool tms320c3x_device::native_run(int kind)
{
	const C3xNativeRoutine &r = kNativeRoutines[kind];
	const uint32_t entry = m_pc;
	if (kind == 14)
	{
		if (m_icount < r.cycles || m_delayed || m_is_lopower || (IREG(TMR_ST) & RMFLAG)) return false;
		native_runs[kind]++;
		if (native_check) native_ex_lights_checked(entry); else m_icount -= native_ex_lights(entry);
		return true;
	}
	if (r.loop)
	{
		// (a pass of the repeat, the repeat being this one: the block from here, or this instruction repeated - which
		// holds interrupts off, m_delayed - and not another)
		const bool rpts = r.cycles == 1;
		if (m_icount < r.cycles || (m_delayed && !rpts) || m_is_lopower || !(IREG(TMR_ST) & RMFLAG) || IREG(TMR_RS) != entry || IREG(TMR_RE) != entry + uint32_t(r.cycles) - 1)
			return false;
		if (kind == 15)
		{
			// (its writes go to the Zeus: not to be done twice, so no check here - whole runs are compared instead)
			if (!on_fifo_words || ((IREG(TMR_AR6) + 8) & 0xffffff) != fifo_addr) return false;
			native_runs[kind]++;
			native_ex_fifo(entry);
			return true;
		}
		native_runs[kind]++;
		if (native_check) return native_loop_checked(kind, entry);
		m_icount -= native_loop(kind, entry);
		return true;
	}
	if (m_icount < r.cycles || m_delayed || m_is_lopower || (IREG(TMR_ST) & RMFLAG)) return false;
	auto run = [&]() {
		int used = r.cycles;
		switch (kind)
		{
		case 1: native_initmat(); break;
		case 2: native_cpymat(entry); break;
		case 3: native_cpyimat(); break;
		case 4: native_matrix_mul(); break;
		case 5: used = native_or_spawn(entry); break;
		case 6: used = native_or_sleep(entry, 2); break;
		case 7: used = native_or_sleep(entry, 1); break;
		}
		m_icount -= used;
	};
	native_runs[kind]++;
	if (!native_check) { run(); return true; }

	// the check: the program's code from this state, then the routine here from the same state
	constexpr int kStack = 12;
	const uint32_t sp = IREG(TMR_SP);
	// (the memory the routine may write besides the stack: the matrix or vector, the process block and the lists' heads)
	uint32_t addr[40];
	int nd = 0;
	auto range = [&](uint32_t a, int n) { for (int k = 0; k < n && nd < 40; k++) addr[nd++] = a + uint32_t(k); };
	const uint32_t dp0 = (IREG(TMR_DP) & 0xff) << 16;
	if (kind == 1) range(IREG(TMR_AR0), 9);
	else if (kind == 4) range(IREG(TMR_R3), 9);
	else if (kind == 5) { const uint32_t fl = dp0 | (RMEM(entry) & 0xffff), ru = dp0 | (RMEM(entry + 5) & 0xffff); range(RMEM(fl), 18); range(fl, 1); range(ru, 1); }
	else if (kind == 6 || kind == 7) range(RMEM(dp0 | (RMEM(entry + 2) & 0xffff)), 6);
	else range(IREG(TMR_AR2), 9);
	tmsreg regs0[36], regs1[36];
	uint32_t stack0[kStack], data0[40], stack1[kStack], data1[40];
	std::copy(std::begin(m_r), std::end(m_r), regs0);
	for (int k = 0; k < kStack; k++) stack0[k] = RMEM(sp - 2 + uint32_t(k));
	for (int k = 0; k < nd; k++) data0[k] = RMEM(addr[k]);
	const int icount0 = m_icount;
	const uint32_t back = RMEM(sp);
	const uint32_t bkmask0 = m_bkmask;
	const uint64_t delay_slots0 = jit_interp[5];   // (the check's own interpreting is not the game's)
	int steps = 0;
	for (; steps < 200 && !(m_pc == back && IREG(TMR_SP) == sp - 1); steps++)
	{
		if ((IREG(TMR_ST) & RMFLAG) && m_pc == IREG(TMR_RE) + 1)
		{
			if (int32_t(--IREG(TMR_RC)) >= 0) m_pc = IREG(TMR_RS);
			else { IREG(TMR_ST) &= ~RMFLAG; m_delayed = false; }
			continue;
		}
		execute_one();
	}
	// (a delayed branch's three instructions and a repeat that has just run out: let the interpreter's loop finish them)
	if ((IREG(TMR_ST) & RMFLAG) && m_pc == IREG(TMR_RE) + 1 && int32_t(--IREG(TMR_RC)) < 0) { IREG(TMR_ST) &= ~RMFLAG; m_delayed = false; }
	jit_interp[5] = delay_slots0;
	std::copy(std::begin(m_r), std::end(m_r), regs1);
	for (int k = 0; k < kStack; k++) stack1[k] = RMEM(sp - 2 + uint32_t(k));
	for (int k = 0; k < nd; k++) data1[k] = RMEM(addr[k]);
	const int icount1 = m_icount;
	const uint32_t pc1 = m_pc;
	std::copy(regs0, regs0 + 36, std::begin(m_r));
	for (int k = 0; k < kStack; k++) WMEM(sp - 2 + uint32_t(k), stack0[k]);
	for (int k = 0; k < nd; k++) WMEM(addr[k], data0[k]);
	m_icount = icount0;
	m_pc = entry;
	m_bkmask = bkmask0;
	m_delayed = false;
	run();
	bool same = m_pc == pc1 && m_icount == icount1;
	for (int k = 0; k < TMR_R8 && same; k++) same = m_r[k].i32[0] == regs1[k].i32[0] && (k >= 8 || m_r[k].i32[1] == regs1[k].i32[1]);
	for (int k = 0; k < kStack && same; k++) same = RMEM(sp - 2 + uint32_t(k)) == stack1[k];
	for (int k = 0; k < nd && same; k++) same = RMEM(addr[k]) == data1[k];
	if (!same && native_mismatch++ < 8)
	{
		std::fprintf(stderr, "NATIVE %s at %06X differs from the program's code (%d steps): pc %06X / %06X, cycles %d / %d\n", r.name, entry, steps, m_pc, pc1, icount0 - m_icount, icount0 - icount1);
		for (int k = 0; k < TMR_R8; k++)
			if (m_r[k].i32[0] != regs1[k].i32[0] || (k < 8 && m_r[k].i32[1] != regs1[k].i32[1]))
				std::fprintf(stderr, "  register %d: %08X.%02X here, %08X.%02X the program's\n", k, m_r[k].i32[0], m_r[k].i32[1] & 0xff, regs1[k].i32[0], regs1[k].i32[1] & 0xff);
		for (int k = 0; k < kStack; k++) if (RMEM(sp - 2 + uint32_t(k)) != stack1[k]) std::fprintf(stderr, "  stack %+d: %08X here, %08X the program's\n", k - 2, RMEM(sp - 2 + uint32_t(k)), stack1[k]);
		for (int k = 0; k < nd; k++) if (RMEM(addr[k]) != data1[k]) std::fprintf(stderr, "  data %d: %08X here, %08X the program's\n", k, RMEM(addr[k]), data1[k]);
	}
	return true;
}

#undef NPUSH
#undef NPOP
