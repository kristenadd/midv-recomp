// Headless test driver: runs N frames and writes a PNG screenshot.
#include <map>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "net/room.h"
#include "net/waitroom.h"
#include "machine/autosetup.h"
#include "machine/cmos.h"
#include <algorithm>
#include "machine/recomp_module.h"
#include <chrono>
#include <thread>
#include <cmath>
#include <sstream>
#include "profiler.h"
#include "platform/os.h"
#include "machine/midvunit.h"
#include "machine/telemetry.h"
#include "machine/offroad_pilot.h"
#include "input/ffb_modern.h"
#include "input/wheel_shake.h"
#include "../third_party/miniz/miniz.h"

int main(int argc, char **argv)
{
	// RECOMP_DLL=<module>: the program recompiled on a first start (tools/recomp), loaded before the machine is made
	if (const char *rd = getenv("RECOMP_DLL"))
	{
		std::string err;
		if (!recomp_load_module(rd, err)) { fprintf(stderr, "recompiled module: %s%c", err.c_str(), 10); return 3; }
	}
	std::string rom = "D:/Mame/roms/crusnusa.zip", shot = "shot.png", ver = "4.5";
	int frames = 300;
	std::string wav, makenv, savenv, loadnv;
	bool autoplay = false; int seq = 0;
	struct Ev { int at, dur; uint16_t bit; bool in1 = false; };
	std::vector<Ev> evs;
	struct Ax { int at; char which; int val; };
	std::vector<Ax> axes;
	struct Gear { int at, val; };
	std::vector<Gear> gears;
	for (int i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "--rom") && i + 1 < argc) rom = argv[++i];
		else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--shot") && i + 1 < argc) shot = argv[++i];
		else if (!strcmp(argv[i], "--press") && i + 1 < argc)
		{   // name@frame+dur  e.g. test@2000+10
			std::string a = argv[++i]; char n[32]; int at, dur;
			unsigned raw = 0; char word = 0;
			if (sscanf(a.c_str(), "in%cx%x@%d+%d", &word, &raw, &at, &dur) == 4 && (word == '0' || word == '1'))
				evs.push_back({at, dur, uint16_t(raw), word == '1'});   // (in0x<hex> / in1x<hex>: a bit of the input word itself)
			else if (sscanf(a.c_str(), "%31[a-z0-9]@%d+%d", n, &at, &dur) == 3)
			{
				std::string nm = n; uint16_t b = 0;
				if (nm == "test") b = in0bit::TEST; else if (nm == "coin") b = in0bit::COIN1;
				else if (nm == "start") b = in0bit::START; else if (nm == "voldn") b = in0bit::VOLDN; else if (nm == "volup") b = in0bit::VOLUP; else if (nm == "service") b = in0bit::SERVICE;
				// (the view buttons and the radio button are on the second input port)
				const uint16_t b1 = nm == "view1" ? in1bit::VIEW1 : nm == "view2" ? in1bit::VIEW2 : nm == "view3" ? in1bit::VIEW3 : nm == "radio" ? in1bit::RADIO : uint16_t(0);
				evs.push_back({at, dur, b1 ? b1 : b, b1 != 0});
			}
		}
		else if (!strcmp(argv[i], "--axis") && i + 1 < argc)
		{   // w|a|b@frame=value
			char c; int at, v; std::string a = argv[++i];
			if (sscanf(a.c_str(), "%c@%d=%d", &c, &at, &v) == 3) axes.push_back({at, c, v});
		}
		else if (!strcmp(argv[i], "--gear") && i + 1 < argc)
		{
			int at, val;
			if (sscanf(argv[++i], "%d=%d", &at, &val) == 2) gears.push_back({at, val});
		}
		else if (!strcmp(argv[i], "--make-nv") && i + 1 < argc) makenv = argv[++i];
		else if (!strcmp(argv[i], "--save-nv") && i + 1 < argc) savenv = argv[++i];
		else if (!strcmp(argv[i], "--load-nv") && i + 1 < argc) loadnv = argv[++i];
		else if (!strcmp(argv[i], "--autoplay")) autoplay = true;
		else if (!strcmp(argv[i], "--seq") && i + 1 < argc) seq = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--wav") && i + 1 < argc) wav = argv[++i];
		else if (!strcmp(argv[i], "--ver") && i + 1 < argc) ver = argv[++i];
	}
	MidVUnit m;
	std::string err;
	// A crash in translated code: which block of the game it was in (the guest address), before the program ends.
	static MidVUnit *crash_machine = nullptr;
	crash_machine = &m;
#ifdef _WIN32
	SetUnhandledExceptionFilter([](EXCEPTION_POINTERS *e) -> LONG {
		const void *at = e->ExceptionRecord->ExceptionAddress;
		const uint32_t block = crash_machine->cpu_debug().jit_guest_pc(at);
		fprintf(stderr, "CRASH code %08lX at host %p, translated block of guest pc %06X, last guest pc %06X, access %p%c", e->ExceptionRecord->ExceptionCode, at, block,
		        crash_machine->cpu_debug().pc(), reinterpret_cast<void *>(e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0), 10);
		// (the host function, and the return addresses on the stack that lie in the program: who called it)
		HANDLE pr = GetCurrentProcess();
		SymInitialize(pr, nullptr, TRUE);
		auto name = [&](DWORD64 a) {
			char buf[sizeof(SYMBOL_INFO) + 256] = {}; SYMBOL_INFO *si = reinterpret_cast<SYMBOL_INFO *>(buf); si->SizeOfStruct = sizeof(SYMBOL_INFO); si->MaxNameLen = 255;
			DWORD64 d = 0;
			if (SymFromAddr(pr, a, &d, si)) fprintf(stderr, "  %s+%llX%c", si->Name, (unsigned long long)d, 10);
		};
		name(reinterpret_cast<DWORD64>(at));
		const DWORD64 *sp = reinterpret_cast<const DWORD64 *>(e->ContextRecord->Rsp);
		const DWORD64 base = reinterpret_cast<DWORD64>(GetModuleHandleA(nullptr));
		for (int i = 0, n = 0; i < 400 && n < 8; i++) if (sp[i] > base && sp[i] < base + 0x4000000) { name(sp[i]); n++; }
		fflush(stderr);
		return EXCEPTION_EXECUTE_HANDLER;
	});
#endif
	if (!m.load_roms(rom, ver, err)) { fprintf(stderr, "ROM error: %s\n", err.c_str()); return 1; }
	if (m.is_world()) m.inputs.dsw = 0xf9ec;
	if (m.is_offroad()) m.inputs.dsw = 0xfffd;   // (MAME's defaults: no link, USA coinage, the gear switch normally open)
	std::vector<int16_t> pcm; double rate = 0; int blocks = 0;
	m.on_audio = [&](const int16_t *b, int n, double r) {
		pcm.insert(pcm.end(), b, b + n); if (rate == 0) rate = r; blocks++; };
	if (const char *sc = getenv("STEADY")) { m.steady_cadence = atoi(sc); m.rom_patches.cruise_leg_rate = atoi(sc) != 0; }   // (0 = the machine as it is)
	if (const char *lr = getenv("LEGRATE")) m.rom_patches.cruise_leg_rate = atoi(lr) != 0;
	// (STEADY: 0 machine, 1 due frames only (default), 2 before every vblank, 3 the native schedule)
	m.quad_stats = getenv("QUADSTAT") != nullptr || getenv("POLYLOG") != nullptr;   // polygon statistics; POLYLOG=<csv>: one line per game picture
	if (const char *pl = getenv("POLYLOG")) m.poly_log = fopen(pl, "w");
	m.steady_budget_ms = getenv("STEADY_MS") ? atof(getenv("STEADY_MS")) : 0.0;   // headless runs are not paced: no host time limit
	if (const char *dd = getenv("DD")) m.rom_patches.draw_distance_pct = atoi(dd);
	if (getenv("PCHIST")) m.m_pchist_on = true;
	if (const char *wm = getenv("WM")) m.rom_patches.wide_margin = atoi(wm);
	if (getenv("WM") && getenv("WMPAGE")) m.set_wide_margin(m.rom_patches.wide_margin);   // (also the machine's wide page state: what world_shown() reports)
	if (getenv("NORASTER")) m.skip_raster = true;
	if (const char *ex = getenv("EXPORT")) { TexRepl::Config tc; tc.dump = true; tc.dump_dir = ex; tc.variants = getenv("EXPORTVAR") != nullptr; m.texrepl.configure(tc); }
	if (const char *rp = getenv("REPLACE"))
	{   // load timing of a replacement pack
		TexRepl::Config tc; tc.replace = true; tc.repl_dir = rp; m.texrepl.m_log_misses = getenv("REPLMISS") != nullptr; if (const char *mb = getenv("REPLACEMB")) tc.budget_mb = atoi(mb); m.texrepl.configure(tc);
		std::string log; const auto t0 = std::chrono::steady_clock::now();
		m.texrepl.load(log);
		fprintf(stderr, "REPLACE load %.0f ms: %s", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), log.c_str());
	}
	if (const char *rb = getenv("RB")) m.rom_patches.rubberband_pct = atoi(rb);
	// LINK=host:<port>:<cabinet>:<cabinets> or LINK=join:<address>:<port>:<cabinet>:<cabinets>: the link to other cabinets
	// (vunit_comm.h) - e.g. two tools on this PC, LINK=host:7770:1:2 and LINK=join:127.0.0.1:7770:2:2. LINKSYNC=1: wait
	// for the other cabinets' packets. LINKLOG=<every>: the link's state every that many frames.
	// WAITROOM=host:<port>:<game>:<guests> or WAITROOM=join:<address>:<port>:<name>: the launcher's waiting room
	// (net/waitroom.h) without a launcher - the host opens the room, waits for that many guests (twenty seconds at most),
	// prints who is there and starts; a guest joins, prints the list it is given and waits for the start.
	if (const char *wr = getenv("WAITROOM"))
	{
		WaitRoom room;
		std::string err;
		char game[16] = {}, addr[128] = {}, name[32] = {};
		int port = 0, guests = 0;
		const bool host = sscanf(wr, "host:%d:%15[a-z]:%d", &port, game, &guests) == 3;
		if (!host && sscanf(wr, "join:%127[^:]:%d:%31s", addr, &port, name) != 3) { fprintf(stderr, "WAIT bad WAITROOM%c", 10); return 2; }
		if (host ? !room.open(port, game, "Host", strcmp(game, "usa") ? 4 : 2, false, err) : !room.join(addr, port, name, err)) { fprintf(stderr, "WAIT failed: %s%c", err.c_str(), 10); return 2; }
		const auto t0 = std::chrono::steady_clock::now();
		auto secs = [&]() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
		size_t shown = 0;
		bool told = false;
		while (secs() < 20.0 && room.active())
		{
			room.poll();
			if (room.members().size() != shown)
			{
				shown = room.members().size();
				std::string list;
				for (const WaitRoom::Member &m : room.members()) list += " " + std::to_string(m.cabinet) + ":" + m.name;
				fprintf(stderr, "WAIT %s sees%s (this one is cabinet %d, game %s)%c", host ? "host" : name, list.c_str(), room.cabinet(), room.game().c_str(), 10);
			}
			if (host && !told && int(room.members().size()) == guests + 1 && secs() > 2.0) { room.start(); told = true; fprintf(stderr, "WAIT host starts the game%c", 10); }
			if (room.started()) { if (!host) fprintf(stderr, "WAIT %s is told to start %s as cabinet %d, joining %s:%d%c", name, room.game().c_str(), room.cabinet(), room.address().c_str(), room.port(), 10); break; }
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		if (!room.started()) fprintf(stderr, "WAIT %s: no start (%s)%c", host ? "host" : name, room.note().c_str(), 10);
		if (host) std::this_thread::sleep_for(std::chrono::milliseconds(300));   // (the lines to the guests go out)
		return 0;
	}
	// ROOMTEST=<port>[,upnp]: what finds and reaches a room (net/room.h), without a game - this PC's address, an invite
	// code there and back, the rooms that answer on the local network, and with ",upnp" the router's port opened and closed
	if (const char *rt = getenv("ROOMTEST"))
	{
		const int port = atoi(rt);
		const std::string lan = room::local_ip(), code = room::invite_encode(lan, port);
		{ std::string all; for (const std::string &ip : room::local_ips()) all += " " + ip; fprintf(stderr, "ROOM this PC's addresses:%s%c", all.c_str(), 10); }
		std::string back; int bport = 0;
		const bool ok = room::invite_decode(code, back, bport);
		fprintf(stderr, "ROOM local address %s, invite code %s -> %s:%d (%s)%c", lan.c_str(), code.c_str(), back.c_str(), bport, ok && back == lan && bport == port ? "the same" : "DIFFERENT", 10);
		std::string a2; int p2 = 0;
		std::string typo = code; if (!typo.empty()) typo[1] = typo[1] == '7' ? '8' : '7';
		fprintf(stderr, "ROOM a mistyped code (%s) is %s; \"example.org:7000\" is %s%c", typo.c_str(), room::invite_decode(typo, a2, p2) ? "TAKEN" : "refused",
		        room::invite_decode("example.org:7000", a2, p2) && a2 == "example.org" && p2 == 7000 ? "taken as an address" : "WRONG", 10);
		for (const room::Found &r : room::lan_find(port, 1200))
			fprintf(stderr, "ROOM found: %s:%d game %s, %d of %d, \"%s\"%c", r.address.c_str(), r.port, r.game.c_str(), r.players, r.cabinets, r.name.c_str(), 10);
		if (strstr(rt, "upnp"))
		{
			std::string ext, err;
			const bool up = room::upnp_open(port, ext, err);
			fprintf(stderr, "ROOM router: %s%s%s%c", up ? "port opened, public address " : "not opened: ", up ? ext.c_str() : err.c_str(), up ? "" : "", 10);
			if (up) { fprintf(stderr, "ROOM internet invite code %s%c", room::invite_encode(ext, port).c_str(), 10); room::upnp_close(port); }
		}
		if (const char *lb = getenv("ROOMLOBBY"))
		{
			std::string err; std::vector<room::Found> rooms;
			room::Found me; me.game = "usa"; me.port = port; me.cabinets = 2; me.players = 1; me.name = "Test room";
			fprintf(stderr, "ROOM lobby announce: %s%c", room::lobby_announce(lb, me, err) ? "ok" : err.c_str(), 10);
			const bool got = room::lobby_list(lb, "usa", rooms, err);
			fprintf(stderr, "ROOM lobby list: %s, %zu rooms%c", got ? "ok" : err.c_str(), rooms.size(), 10);
			for (const room::Found &r : rooms) fprintf(stderr, "ROOM lobby room: %s:%d %d of %d \"%s\"%c", r.address.c_str(), r.port, r.players, r.cabinets, r.name.c_str(), 10);
			fprintf(stderr, "ROOM lobby remove: %s%c", room::lobby_remove(lb, me, err) ? "ok" : err.c_str(), 10);
		}
		return 0;
	}
	static int link_cabinet = 0, link_cabinets = 2;
	if (const char *lk = getenv("LINK"))
	{
		char mode[8] = {}, addr[128] = {}; int port = 0;
		const bool host = sscanf(lk, "host:%d:%d:%d", &port, &link_cabinet, &link_cabinets) == 3;
		if (host || sscanf(lk, "%7[a-z]:%127[^:]:%d:%d:%d", mode, addr, &port, &link_cabinet, &link_cabinets) == 5)
		{
			std::string err;
			m.link.framesync = getenv("LINKSYNC") != nullptr;
			m.link.room_cabinets = link_cabinets;   // (the host's room: as many guests as the cabinets given)
			if (!m.link.start(host, addr, port, err)) { fprintf(stderr, "link: %s%c", err.c_str(), 10); return 2; }
			if (host)
			{
				m.link.lan_question = room::kLanQuestion;
				m.link.lan_reply = room::lan_answer(m.is_offroad() ? "offroad" : m.is_world() ? "world" : "usa", port, link_cabinets, 1, "Test room");
			}
			m.inputs.dsw = m.link_dsw(m.inputs.dsw, link_cabinet, link_cabinets);
			if (const char *d = getenv("LINKDSW")) m.inputs.dsw = uint16_t(strtoul(d, nullptr, 16));   // (testing: the switches as given)
			m.reset();
		}
	}
	if (const char *oc = getenv("OC")) m.cpu_overclock = atoi(oc);
	if (getenv("NOGARAGEFIX") || getenv("BLITNS")) m.rom_patches.world_garage_timeout = false;
	if (const char *bn = getenv("BLITNS")) { m.blit_ns_per_pixel = atof(bn); if (const char *c2 = strchr(bn, 44)) m.blit_ns_per_polygon = atof(c2 + 1); }   // BLITNS=<ns per pixel>[,<ns per polygon>]: the drawing hardware's time (World)
	if (const char *rf = getenv("RECTFILE")) m.texrepl.rect_log = fopen(rf, "w");   // RECTFILE=<file> (with EXPORT or REPLACE): every polygon's texture rectangle once
	if (getenv("NOLOD")) m.rom_patches.no_lod = true;   // the full model at any distance
	if (const char *wl = getenv("WIDELOG")) m.wide_log_from = strtoull(wl, nullptr, 10);   // WIDELOG=<frame>: a line per picture from then on (mode, flags, backdrop, 2D quads)
	if (getenv("NOSELHOLD")) m.world_hold_track_textures = false;   // the track's textures written over the selection screens' sheet, as loaded
	if (getenv("ROUTINES")) m.debug_routines = true;
	if (const char *ao = getenv("AUTOOC")) m.auto_overclock = atoi(ao) != 0;
	if (getenv("ATTRACTALWAYS")) m.rom_patches.attract_sound_always = true;   // Cruis'n USA and World: the attract sound at every demo drive (Android)
	if (getenv("SKIPTESTS")) m.rom_patches.skip_chip_tests = true;   // the power-up without its ROM and texture RAM tests (Android)
	if (getenv("SMOOTH")) m.rom_patches.smooth_frames = true;
	// NATIVERATE=1: a game frame per vblank in a race (MidVUnit::native_rate). NRFAST=<hex,hex,...>: the wake addresses of
	// the processes that run every frame, instead of the machine's list. NRCENSUS=1: the processes a race runs, at the end.
	if (getenv("NATIVERATE")) m.native_rate = atoi(getenv("NATIVERATE")) != 0;
	if (const char *nf = getenv("NRFAST"))
	{
		m.native_rate_fast.clear();
		for (const char *p = nf; *p;) { char *e; const unsigned long v = strtoul(p, &e, 16); if (e == p) break; m.native_rate_fast.push_back(uint32_t(v)); p = *e ? e + 1 : e; }
		std::sort(m.native_rate_fast.begin(), m.native_rate_fast.end());
	}
	m.native_rate_census = getenv("NRCENSUS") != nullptr;
	if (const char *dt = getenv("DCSTHREAD")) m.dcs_thread = atoi(dt);
	if (getenv("PALDISPLAY")) m.palette_on_display = true;
	if (const char *pin = getenv("PIN"))
	{
		// PIN=<main>,<rasteriser>,<sound CPU>: the threads' cores (Android / Linux)
		int a = -1, b = -1, c = -1;
		std::sscanf(pin, "%d,%d,%d", &a, &b, &c);
		if (a >= 0) fprintf(stderr, "main thread on core %d: %s%c", a, os::pin_thread_to_core(a) ? "yes" : "refused", 10);
		m.raster_core = b; m.dcs_core = c;
	}
	if (getenv("RASTERTHREAD")) m.raster_thread = atoi(getenv("RASTERTHREAD")) != 0;   // RASTERTHREAD=1: the rasteriser on its own thread (raster_worker.h)   // PALDISPLAY=1: the frame left as palette indices, as the Android program has it (timing tests)
	if (m.is_world() && m.steady_cadence != 3) m.steady_cadence = 0;
	if (m.is_offroad() && m.steady_cadence != 3) m.steady_cadence = 0;   // (Off Road Challenge: the machine as it is, or the native schedule)   // (USA's steady cadence reads USA addresses; the native schedule knows both games)
	m.fixed_clock = getenv("REALCLOCK") == nullptr;   // test runs repeat exactly (REALCLOCK=1: the host's time, as in the game)
	if (getenv("JIT")) m.cpu_debug().jit_enabled = atoi(getenv("JIT")) != 0;   // JIT=1: native blocks (see tms320c3x_jit.cpp)
	if (getenv("JIT")) m.cpu_debug().jit_native = atoi(getenv("JIT")) != 2;    // JIT=2: calls of the handlers only
	static std::vector<uint64_t> dcs_hist;
	if (getenv("DCSPROF") && m.dcs()) { dcs_hist.assign(0x4000, 0); m.dcs()->cpu_debug().pc_hist = dcs_hist.data(); m.dcs_thread = 0; }   // DCSPROF=1: where the sound CPU's instructions go
	if (getenv("DCSNOSKIP") && m.dcs()) m.dcs()->cpu_debug().skip_wait_loops = false;   // every pass of the sound CPU's wait loops is executed
	if (getenv("DCSJIT") && m.dcs()) m.dcs()->cpu_debug().jit_enabled = atoi(getenv("DCSJIT")) != 0;   // DCSJIT=0: the sound CPU interpreted (the reference)
	if (getenv("JITSTAT")) m.cpu_debug().jit_stats = true;
	if (getenv("JITFLOAT")) m.cpu_debug().jit_float = atoi(getenv("JITFLOAT")) != 0;   // JITFLOAT=0: the floating point routines called, not written out   // JITSTAT=1: how many of the executed instructions are x86 code of their own
	if (getenv("LINKSTAT")) m.cpu_debug().jit_linkstat = true;
	if (getenv("NOLINK")) m.cpu_debug().jit_link = false;   // every block returns to the run loop
	// STATIC=1: the static program - nothing is translated while it runs; what the recompiled module has no block for is interpreted
	if (getenv("STATIC") && atoi(getenv("STATIC"))) { m.cpu_debug().jit_static = true; if (m.dcs()) m.dcs()->cpu_debug().jit_static = true; }
	// STATIC=2: and strict, as the game programs run - nothing is interpreted, a missing block stops the processor
	if (getenv("STATIC") && atoi(getenv("STATIC")) >= 2) { m.cpu_debug().jit_strict = true; if (m.dcs()) m.dcs()->cpu_debug().jit_strict = true; }
	if (const char *nr = getenv("NATIVE")) m.native_routines = atoi(nr) != 0;   // NATIVE=0: the program's own routines instead of the hand-written ones (c3x_native.ipp)
	if (const char *sb = getenv("SYNCBUDGET")) m.sync_budget_vblanks = atoi(sb);   // SYNCBUDGET=<vblanks>: how far the main loop may run in one vblank (native schedule; 0 the machine's choice)
	if (getenv("NATIVECHECK")) m.cpu_debug().native_check = true;               // NATIVECHECK=1: every call of a hand-written routine compared with the program's code
	if (getenv("NATIVEHASH")) m.cpu_debug().native_enabled = false;
	if (const char *dp = getenv("DEPTHPOINTS")) m.rom_patches.depth_points = atoi(dp) != 0;   // DEPTHPOINTS=0: Off Road Challenge's projection loops as they are
	if (const char *qd = getenv("QUADDUMP")) m.quad_dump = fopen(qd, "wb");
	if (getenv("DEPTHSTAT")) m.depth_stats = true;   // DEPTHSTAT=1: how many polygons have a depth (MidVUnit::quad_z), and how far the farthest of each picture is
	if (getenv("NOAHEAD")) m.cpu_debug().jit_translate_ahead = false;   // blocks only as the program reaches them
	if (getenv("RECOMP")) m.cpu_debug().recomp_enabled = atoi(getenv("RECOMP")) != 0;
	if (getenv("RECOMP") && m.dcs()) m.dcs()->cpu_debug().recomp_enabled = atoi(getenv("RECOMP")) != 0;
	static std::vector<uint32_t> recomp_missed;
	static std::vector<uint32_t> dcs_missed;
	if (getenv("RECOMPMISS") && m.dcs()) m.dcs()->cpu_debug().recomp_missed = &dcs_missed;
	if (getenv("RECOMPMISS")) m.cpu_debug().recomp_missed = &recomp_missed;   // RECOMPMISS=1: which blocks were translated because the recompiled program had none   // RECOMP=0: the recompiled program not used (everything translated)
	// RECOMP_OUT=<path>: the recompiler (tools/recomp). The run translates as usual and keeps every block it makes; at the end
	// they are written as C++ to <path>_0.cpp .. <path>_<RECOMP_PARTS - 1>.cpp, named RECOMP_NAME (default: the version).
	if (getenv("RECOMP_OUT")) { m.cpu_debug().jit_enabled = true; m.cpu_debug().recomp_collect = true; m.cpu_debug().recomp_enabled = false; }
	if (getenv("RECOMP_OUT")) m.cpu_debug().jit_link = false;   // (every block through the run loop, which notes that it ran: what is code for certain)
	// ...with subpixel and idle_skip on, whose hooks are only set when they are on (setup_*_hooks): a module holds the
	// hooks of the run that made it - a block begins at each hook, and a hook inside a block is never asked. Until
	// 12 December 2026 the modules were made with subpixel off, and in a game program the backdrop between whole pixels
	// did nothing (the user: "Drehungen so sprunghaft"; the sky in steps of about 3 of the arcade's pixels). A block that
	// begins at a hook is the same code for a player who has the setting off: that game sets no hook there. (Not so the
	// wide picture's margin and a draw distance above 100 %: they patch the program, and a module made with them did not
	// hold the program of other settings - "no recompiled code for address 0000D0". Their hooks: STATUS.md, open.)
	if (getenv("RECOMP_OUT"))
	{
		m.subpixel = true;
		m.idle_skip = true;
	}
	// (the sound program too: <path>_dcs_<k>.cpp, RECOMP_DCS_PARTS files)
	if (getenv("RECOMP_OUT") && m.dcs()) { m.dcs()->cpu_debug().jit_enabled = true; m.dcs()->cpu_debug().recomp_collect = true; m.dcs()->cpu_debug().recomp_enabled = false; }
	if (const char *il = getenv("INTROLONG")) m.intro_long_window = atoi(il) != 0;   // INTROLONG=0: the original active window during the drive out of the garage
	m.clean_sky = getenv("CLEANSKY") != nullptr;
	m.dbg_sky_log = getenv("SKYLOG") != nullptr;
	if (const char *tw = getenv("TEXWHY")) m.dbg_tex = uint32_t(strtoul(tw, nullptr, 16));   // TEXWHY=<hex texel>: who writes that byte of the texture RAM
	m.reset();
	// The C31 return stack is in on-chip RAM, so use the machine memory map.
	if (getenv("CALLWATCH") || (getenv("WORLDTRACK") && ver == "world-2.4"))
	{
		const uint32_t pc = getenv("CALLWATCH") ? uint32_t(strtoul(getenv("CALLWATCH"), nullptr, 16)) : ~0u;
		const int track = getenv("WORLDTRACK") && ver == "world-2.4" ? atoi(getenv("WORLDTRACK")) : -1;
		auto previous = m.cpu_debug().on_hook;
		m.cpu_debug().hook_pc[15] = pc;
		if (track >= 0) { m.cpu_debug().hook_pc[14] = 0x6A81; m.cpu_debug().hook_pc[13] = 0x7FD6; m.cpu_debug().hook_pc[12] = 0x7A6F; }
		m.cpu_debug().refresh_hooks();
		m.cpu_debug().on_hook = [&m, pc, track, previous]() {
			if (track >= 0 && m.frames() > 1400 && (m.cpu_pc() == 0x6A81 || m.cpu_pc() == 0x7FD6 || m.cpu_pc() == 0x7A6F)) { fprintf(stderr, "WORLDTRACK pc=%X was=%u selected %d at frame %llu\n", m.cpu_pc(), m.ram_peek(0xEBE6), track, (unsigned long long)m.frames()); m.ram_poke(0xEBE6, uint32_t(track)); }
			if (m.cpu_pc() == pc)
			{
				const uint32_t sp = m.cpu_debug().reg(20);
				fprintf(stderr, "CALLWATCH f%llu pc=%06X caller=%06X ar0=%06X ar1=%06X ar2=%06X r0=%08X ar4=%06X ar5=%06X ar7=%06X\n", (unsigned long long)m.frames(), pc, m.ram_peek(sp), m.cpu_debug().reg(8), m.cpu_debug().reg(9), m.cpu_debug().reg(10), m.cpu_debug().reg(0), m.cpu_debug().reg(12), m.cpu_debug().reg(13), m.cpu_debug().reg(15));
			}
			return previous ? previous() : false;
		};
	}
	if (!loadnv.empty() && !m.load_nvram(loadnv)) { fprintf(stderr, "Cannot load CMOS: %s\n", loadnv.c_str()); return 1; }
	if (getenv("DEFAULT_NV")) m.load_default_nvram();
	if (const char *adj = getenv("ADJ")) { int idx, val, n = 0; const char *q = adj; while (sscanf(q, "%d=%d%n", &idx, &val, &n) == 2) { if (m.is_world() || m.is_offroad()) cmos::set_world(m.nvram(), idx, uint32_t(val)); else cmos::set(m.nvram(), idx, uint32_t(val)); q += n; if (*q == ',') q++; } }
	if (!makenv.empty()) { run_auto_setup(m); m.save_nvram(makenv); fprintf(stderr, "saved %s\n", makenv.c_str()); return 0; }
	const auto wall0 = std::chrono::steady_clock::now();
	SampleProfiler prof;
	if (getenv("PROFILE"))
	{
		// translated code by the address of its block (tools: sym45.txt gives the routine)
		prof.name_unknown = [&m](DWORD64 a) { const uint32_t pc = m.cpu_debug().jit_guest_pc(reinterpret_cast<const void *>(a)); char t[32]; std::snprintf(t, sizeof t, pc == ~0u ? "?" : "JIT %05X", pc); return std::string(t); };
		prof.start();
	}
	if (const char *rp = getenv("REPLAY"))
	{
		// REPLAY=<file> SHOTDIR=<dir> [SHOTFROM=f]: the video hardware fed with the accesses MAME's program made
		// (tools/mamecmp/record.lua: records of three words - address, data, time in the frame with bit 31 for a read; address
		// 0xFFFFFFFF ends a picture), a picture per frame as f%06d.png. The CPU does not run. tools/mamecmp/README.md.
		FILE *in = fopen(rp, "rb");
		if (!in) { fprintf(stderr, "Cannot open %s\n", rp); return 1; }
		const int from = getenv("SHOTFROM") ? atoi(getenv("SHOTFROM")) : 0;
		uint32_t rec[3]; int f = 0; unsigned long long n = 0;
		while (fread(rec, 4, 3, in) == 3)
		{
			if (rec[0] != 0xFFFFFFFFu) { m.replay_access(rec[2] & 0xffff, (rec[2] >> 31) != 0, rec[0], rec[1]); n++; continue; }
			m.replay_frame_end();
			if (f >= from && getenv("SHOTDIR"))
			{
				const int w = m.screen_w(), h = m.screen_h();
				std::vector<uint8_t> rgb(size_t(w) * h * 3);
				for (int y = 0; y < h; y++)
					for (int x = 0; x < w; x++)
					{
						const uint32_t c = m.frame_rgba()[y * MidVUnit::FRAME_STRIDE + x];
						uint8_t *d = &rgb[(size_t(y) * w + x) * 3];
						d[0] = c >> 16; d[1] = c >> 8; d[2] = c;
					}
				size_t len = 0; void *png = tdefl_write_image_to_png_file_in_memory(rgb.data(), w, h, 3, &len);
				char name[300]; std::snprintf(name, sizeof(name), "%s/f%06d.png", getenv("SHOTDIR"), f);
				if (FILE *fp = fopen(name, "wb")) { fwrite(png, 1, len, fp); fclose(fp); }
				mz_free(png);
			}
			f++;
		}
		fclose(in);
		fprintf(stderr, "replayed %d frames, %llu accesses\n", f, n);
		return 0;
	}
	for (int f = 0; f < frames; f++)
	{
		for (auto &a : axes) if (a.at == f) { if (a.which == 'w') m.inputs.wheel = a.val; else if (a.which == 'a') m.inputs.accel = a.val; else m.inputs.brake = a.val; }
		for (auto &g : gears) if (g.at == f) m.inputs.gear = g.val;
		m.inputs.in0 = 0xffff;
		m.inputs.in1 = 0x007f;
		for (auto &e : evs) if (f >= e.at && f < e.at + e.dur) (e.in1 ? m.inputs.in1 : m.inputs.in0) &= ~e.bit;
		if (autoplay)
		{
			int af = f - 1355;
			auto hit = [&](int at) { return af >= at && af < at + 6; };
			if (hit(60) || hit(80) || hit(100)) m.inputs.in0 &= ~in0bit::COIN1;
			if (hit(140) || hit(320) || hit(500) || hit(680) || hit(860) || hit(1040)) m.inputs.in0 &= ~in0bit::START;
			if (af > 1300) m.inputs.accel = 255;
		}
		// APPPLAY=1: the Android program's autoplay (main_android.cpp) - a coin every 600 frames, start every 180, the
		// throttle on from frame 200 - so that its races can be timed here
		if (getenv("APPPLAY"))
		{
			if (f % 600 >= 30 && f % 600 < 40) m.inputs.in0 &= uint16_t(~in0bit::COIN1);
			if (f % 180 >= 100 && f % 180 < 110) m.inputs.in0 &= uint16_t(~in0bit::START);
			if (f > 200) m.inputs.accel = 255;
		}
		// PUMP=<from>,<to>[,<half>]: the throttle on and off every <half> vblanks (30) between those frames - the engine
		// revved on the start line. REVLOG=<from>: a line per vblank from there of what the engine's force reads
		if (const char *pu = getenv("PUMP"))
		{
			int a = 0, b = 0, h = 30;
			if (sscanf(pu, "%d,%d,%d", &a, &b, &h) >= 2 && f >= a && f < b) m.inputs.accel = ((f - a) / std::max(h, 1)) % 2 ? 0 : 255;
		}
		if (const char *rl = getenv("REVLOG"); rl && f >= atoi(rl))
		{
			static FfbModern fx;
			Telemetry t;
			const bool ok = m.read_telemetry(t);
			fx.frame(ok ? t : Telemetry{}, 0.0f, 0.0f, float(m.inputs.accel) / 255.0f);
			float o = 0;
			for (int k = 0; k < 4; k++) o += fx.step(1.0 / 232.0) / 4.0f;
			fprintf(stderr, "REV %d ok=%d acc=%d spd=%.2f rpm=%.2f thr=%.2f gear=%d kick=%.3f shake=%.3f out=%+.3f\n", f, int(ok), m.inputs.accel, t.speed, t.rpm,
			        t.throttle, t.gear, fx.rev_kick(), fx.rev_shake(), o);
		}
		if (const char *rs = getenv("RAMSNAP"))
		{   // RAMSNAP=<from>,<count>,<f1>,<f2>,...: RAM words from <from> written at those frames (SNAP lines)
			int from = 0, count = 0;
			if (sscanf(rs, "%x,%d", &from, &count) == 2)
				for (const char *p = strchr(strchr(rs, ',') + 1, ','); p; p = strchr(p + 1, ','))
					if (atoi(p + 1) == f)
						for (int i = 0; i < count; i++) fprintf(stderr, "SNAP %d %X %08X\n", f, from + i, unsigned(m.ram_peek(uint32_t(from + i))));
		}
		// TRACK=n: start race n (CHOSEN_RACE is forced until the car is rolling)
		// (Off Road Challenge 1.63: the track is RAM 0x1BECF, the transmission 0x1BED0 - 2 automatic, which the autopilot
		// needs; written until the race is on, as the game program's --track and --autopilot do)
		if (m.is_offroad() && m.ram_peek(0x1C0DC) != 3 && f > 40)
		{
			if (const char *tr = getenv("TRACK")) m.ram_poke(0x1BECF, uint32_t(atoi(tr)));
			if (getenv("AUTOPILOT")) m.ram_poke(0x1BED0, 2);
		}
		if (const char *tr = getenv("TRACK"); tr && !m.is_offroad())
		{
			static bool rolling = false;
			Telemetry t;
			if (!rolling)
			{
				m.ram_poke(0xE664, uint32_t(atoi(tr)));
				if (getenv("USA")) m.ram_poke(0xE666, 1);   // RACE_MODE = RM_USA: the legs follow each other
				if (m.read_telemetry(t) && t.speed > 30) rolling = true;
			}
		}
		// RACEAXIS=w@n=v,a@n=v,b@n=v,...: wheel, throttle, brake set n vblanks after the player's car first moves, so that
		// two runs whose races start at different vblanks get the same drive (Cruis'n USA; the time limit is held as the
		// autopilot holds it). Each vblank of the race then gives an "RA" line: n, position, speed, heading, travel direction.
		// RAOFF=k: each input k vblanks later (a frame per vblank sees the car move one vblank later than the original).
		if (const char *ra = getenv("RACEAXIS"); ra && !m.is_world() && !m.is_offroad())
		{
			static int start = -1;
			Telemetry t;
			const bool in_race = m.read_telemetry(t);
			if (start < 0 && in_race && t.speed > 0.5f) start = f;
			if (start >= 0)
			{
				for (const char *q = ra; *q;)
				{
					char c; int at, v, n = 0;
					if (sscanf(q, "%c@%d=%d%n", &c, &at, &v, &n) != 3) break;
					if (f - start >= at + (getenv("RAOFF") ? atoi(getenv("RAOFF")) : 0)) { if (c == 'w') m.inputs.wheel = uint8_t(v); else if (c == 'a') m.inputs.accel = uint8_t(v); else if (c == 'b') m.inputs.brake = uint8_t(v); }
					q += n; if (*q == ',') q++;
				}
				if (m.ram_peek(0xE634) < 40) m.ram_poke(0xE634, 60);
				if (in_race)
				{
					const uint32_t blk = m.ram_word(0xE8A8);
					auto cf = [&](int o) { return blk ? c3x_to_double(m.ram_peek(blk + uint32_t(o))) : 0.0; };
					fprintf(stderr, "RA %d %.3f %.3f %.3f %.4f %.5f %.5f %.5f %.4f %d %u/%u/%u/%u/%u/%u%c", f - start, cf(0), cf(1), cf(2), t.speed, t.y_rot, t.v_rot, t.d_rot, t.skid, t.onroad,
					        t.hits_light, t.hits_object, t.hits_wall, t.hits_animal, t.hits_hard, t.car_hits, 10);
					// every 30th: "RO n" and each opponent (RACER_PTR, at E8D3 in 4.5: the drive needs 4.5) as x z speed
					if ((f - start) % 30 == 0)
					{
						fprintf(stderr, "RO %d", f - start);
						for (uint32_t i = 0; i < 10; i++)
						{
							const uint32_t o = m.ram_word(0xE8D3 + i);
							if (!o) continue;
							const uint32_t cb = m.ram_word(o + 0x1B);
							fprintf(stderr, " %u:%.0f,%.0f,%.1f", i, c3x_to_double(m.ram_peek(o + 1)), c3x_to_double(m.ram_peek(o + 3)),
							        cb ? c3x_to_double(m.ram_peek(cb + 0x26)) : 0.0);
						}
						fprintf(stderr, "%c", 10);
					}
				}
			}
		}
		// AUTOPILOT=1 / -1 (steering sign): keeps the car near the middle of the road at full throttle, time limit frozen
		if (const char *ap = getenv("AUTOPILOT"))
		{
			static float prev = 0, dfilt = 0; static int pilot_frames = 0;
			static OffroadPilot orp;   // (Off Road Challenge: steered along the opponents' trail, machine/offroad_pilot.h)
			Telemetry t;
			if (m.is_offroad())
			{
				if (orp.step(m, m.inputs.wheel, m.inputs.accel, m.inputs.brake, atoi(ap)))
				{
					if (getenv("AP_LOG") && ++pilot_frames % atoi(getenv("AP_LOG")) == 0)
						fprintf(stderr, "AP f%d x=%.0f z=%.0f spd=%.1f trail=%zu nearest=%zu ahead=%.0f err=%.2f wheel=%d accel=%d brake=%d%c", f, orp.px, orp.pz, orp.speed,
						        orp.trail.size(), orp.nearest, orp.ahead, orp.err, m.inputs.wheel, m.inputs.accel, m.inputs.brake, 10);
				}
				else if (f > 2600 && (f / 6) % 30 == 0) m.inputs.in0 &= ~in0bit::START;
			}
			else if (m.read_telemetry(t))
			{
				const float d = t.dist_to_center - (getenv("AP_OFFSET") ? float(atof(getenv("AP_OFFSET"))) : 0.0f);   // lane offset
				if (d != prev) { dfilt = dfilt * 0.6f + (d - prev) * 0.4f; prev = d; }
				const float kp = getenv("AP_KP") ? float(atof(getenv("AP_KP"))) : 0.10f, kd = getenv("AP_KD") ? float(atof(getenv("AP_KD"))) : 1.2f;
				const float u = std::clamp(kp * d + kd * dfilt, -100.0f, 100.0f) * float(atoi(ap));
				m.inputs.wheel = uint8_t(std::clamp(128.0f + u, 16.0f, 240.0f));
				const int thr = getenv("AP_THROTTLE") ? atoi(getenv("AP_THROTTLE")) : 255;
				m.inputs.accel = uint8_t(std::fabs(d) > 700.0f ? std::min(120, thr) : thr);
				if (!m.is_world() && !m.is_offroad() && m.ram_peek(0xE634) < 40) m.ram_poke(0xE634, 60);   // _countdown (a USA address)
				if (getenv("AP_LOG") && ++pilot_frames % atoi(getenv("AP_LOG")) == 0)
					fprintf(stderr, "AP f%d spd=%.0f dist=%.0f wheel=%d onroad=%X mode=%X race=%u%c", f, t.speed, d, m.inputs.wheel, t.onroad, m.ram_word(0xC8F5), m.ram_word(0xE664), 10);
			}
			else if (f > 2600 && (f / 6) % 30 == 0) m.inputs.in0 &= ~in0bit::START;   // between races: press start now and then to move on
		}
		if (const char *od = getenv("OBJDUMP"))
		{   // OBJDUMP=frame: the large objects on the active list at that frame (id, section group, distance, radius, position)
			if (f == atoi(od))
			{
				fprintf(stderr, "OBJDUMP frame %d mode %X groups %u%c", f, m.ram_word(0xC8F5), m.ram_word(0xE49C), 10);
				int n = 0;
				for (uint32_t o = m.ram_peek(m.ram_word(0x40)); o && o != 0xDEADBEEFu && n < 6000; o = m.ram_peek(o), n++)
				{
					const uint32_t rad = m.ram_peek(o + 0x1D);
					if (int32_t(rad) < 2500) continue;
					fprintf(stderr, "  obj %06X id %04X group %06X dist %d rad %u pos %.0f %.0f %.0f flags %08X%c", o, m.ram_peek(o + 0xF), m.ram_peek(o + 0x1F), int32_t(m.ram_peek(o + 0x1C)), rad,
					        c3x_to_double(m.ram_peek(o + 1)), c3x_to_double(m.ram_peek(o + 2)), c3x_to_double(m.ram_peek(o + 3)), m.ram_peek(o + 0xE), 10);
				}
				fprintf(stderr, "  (%d objects on the active list)%c", n, 10);
				// the loaded sections (index, anchor distance from the camera) and the scenery objects near the camera
				const uint32_t cam = m.ram_word(m.ram_word(0x401D) & 0xffff), tab = m.ram_word(0x3F7A), groups = m.ram_word(0xE49C);
				auto romw = [&](uint32_t a) { return a >= 0xC00000 ? m.rom_word(a - 0xC00000) : m.ram_peek(a); };
				const double cx = c3x_to_double(m.ram_peek(cam)), cz = c3x_to_double(m.ram_peek(cam + 2));
				for (uint32_t g = 0; g < groups && g < 20; g++)
				{
					const uint32_t bin = m.ram_peek(tab + g * 5 + 1);
					const uint32_t w = romw(bin);
					fprintf(stderr, "  section %u: anchor %.0f from the camera (entry %06X flags %08X)%c", m.ram_peek(tab + g * 5 + 4),
					        std::hypot(c3x_to_double(romw(bin + 1)) - cx, c3x_to_double(romw(bin + 3)) - cz), bin, w, 10);
				}
				for (uint32_t list = 0x40; list <= 0x41; list++)
					for (uint32_t o = m.ram_peek(m.ram_word(list)), k = 0; o && o != 0xDEADBEEFu && k < 6000; o = m.ram_peek(o), k++)
					{
						const uint32_t id = m.ram_peek(o + 0xF);
						const double d = std::hypot(c3x_to_double(m.ram_peek(o + 1)) - cx, c3x_to_double(m.ram_peek(o + 3)) - cz);
						if (d < 30000 && (id & 0xF00) != 0x300 && int32_t(m.ram_peek(o + 0x1D)) > 1500)
							fprintf(stderr, "  near: obj %06X id %04X section %u flags %08X rad %u, %.0f from the camera, y %.0f, list %s%c", o, id, m.ram_peek(o + 0x1F) >> 8, m.ram_peek(o + 0xE), m.ram_peek(o + 0x1D), d, c3x_to_double(m.ram_peek(o + 2)), list == 0x40 ? "active" : "idle", 10);
					}
			}
		}
		if (getenv("PALLOG"))
		{   // palettes being loaded / released (RAWLOCS: palette id -> slot, 0 = not loaded), with the frame
			static std::vector<uint32_t> prev(512, 0);
			const uint32_t tab = m.ram_word(0x9EA9);
			std::string on, off;
			char b[16];
			for (uint32_t id = 1; id < 256 && tab; id++)
			{
				const uint32_t v = m.ram_peek(tab + id);
				if ((v != 0) != (prev[id] != 0)) { std::snprintf(b, sizeof b, " %X", id); (v ? on : off) += b; }
				prev[id] = v;
			}
			if (f > 2400 && (!on.empty() || !off.empty())) fprintf(stderr, "PAL f%d mode=%X +[%s] -[%s]%c", f, m.ram_word(0xC8F5), on.c_str(), off.c_str(), 10);
		}
		if (getenv("TRACE") && !m.cpu_debug().trace_jumps) m.cpu_debug().trace_jumps = true;
		if (getenv("SPWATCH") && !m.cpu_debug().trace_step)
		{   // report the instruction after which the stack pointer leaves the on-chip stack area
			m.cpu_debug().trace_jumps = true;
			tms320c3x_device *c = &m.cpu_debug();
			MidVUnit *mp = &m;
			m.cpu_debug().trace_step = [c, mp]() {
				static bool done = false; static uint32_t lastsp = 0x809C00, lastpc = 0;
				const uint32_t sp = c->reg(20);
				if (!done && lastsp >= 0x809C00 && lastsp < 0x809E00 && (sp < 0x809C00 || sp >= 0x809E00) && mp->ram_word(0xC8F5) != 0xFFFFFFFFu && (mp->ram_word(0xC8F5) & 0xf) != 1)
				{
					done = true;
					fprintf(stderr, "SPWATCH: SP %06X -> %06X by the instruction at %06X (mode %X)%c", lastsp, sp, lastpc, mp->ram_word(0xC8F5), 10);
					c->trace_dump(80);
				}
				// STEPLOG=<lo hex>,<hi hex>,<from frame> (with SPWATCH): every instruction executed in that address range, with registers
				static const char *const sl = getenv("STEPLOG");
				if (sl)
				{
					static uint32_t lo = 0, hi = 0; static uint64_t from = 0; static int n = 0;
					if (!hi) { unsigned long long ff = 0; sscanf(sl, "%x,%x,%llu", &lo, &hi, &ff); from = ff; }
					const uint32_t pc = c->pc();
					if (pc >= lo && pc <= hi && mp->frames() >= from && n < 400)
					{
						n++;
						fprintf(stderr, "STEP f%llu %06X  R0=%08X AR0=%06X AR2=%06X AR3=%06X AR4=%06X AR5=%06X RC=%X ST=%X DP=%X%c", (unsigned long long)mp->frames(), pc, c->reg(0), c->reg(8), c->reg(10), c->reg(11), c->reg(12), c->reg(13), c->reg(27), c->reg(21), c->reg(16), 10);
					}
				}
				// MEMWATCH=<hex address>[,<from frame>] (with SPWATCH): every change of that RAM word, with the instruction that made it
				static const uint32_t mw_addr = getenv("MEMWATCH") ? uint32_t(strtoul(getenv("MEMWATCH"), nullptr, 16)) : 0;
				static const uint64_t mw_from = getenv("MEMWATCH") && strchr(getenv("MEMWATCH"), ',') ? strtoull(strchr(getenv("MEMWATCH"), ',') + 1, nullptr, 10) : 0;
				static uint32_t mw_val = 0; static int mw_n = 0;
				if (mw_addr && mp->frames() >= mw_from)
				{
					const uint32_t v = mp->ram_peek(mw_addr);
					if (v != mw_val && mw_n < 40)
					{
						mw_n++;
						fprintf(stderr, "MEMWATCH f%llu RAM[%X] %08X -> %08X by the instruction at %06X  AR4=%06X AR5=%06X AR7=%06X SP=%06X%c", (unsigned long long)mp->frames(), mw_addr, mw_val, v, lastpc, c->reg(12), c->reg(13), c->reg(15), c->reg(20), 10);
						if (getenv("MEMWATCH_DUMP")) c->trace_dump(atoi(getenv("MEMWATCH_DUMP")));
					}
					mw_val = v;
				}
				static bool done2 = false; static uint32_t vec[12] = {}; static int vec_reports = 0;
				if (!done2 && (mp->ram_word(0xC8F5) & 0xf) != 1 && mp->ram_word(0xC8F5) != 0xFFFFFFFFu)
					for (uint32_t k = 0; k < 12; k++)
					{
						const uint32_t v = mp->ram_word(k);
						if (vec[k] && v != vec[k])
						{
							done2 = ++vec_reports >= (getenv("VECWATCH_N") ? atoi(getenv("VECWATCH_N")) : 1);   // (VECWATCH_N: report that many changes)
							vec[k] = v;
							fprintf(stderr, "VECWATCH: RAM[%X] %08X -> %08X by the instruction at %06X (frame mode %X)%c", k, vec[k], v, lastpc, mp->ram_word(0xC8F5), 10);
							c->trace_dump(60);
							break;
						}
						vec[k] = v;
					}
				lastsp = sp; lastpc = c->pc();
			};
		}
		{
			static uint64_t wd = 0;
			if (m.watchdog_resets != wd) { wd = m.watchdog_resets; fprintf(stderr, "RESET: watchdog fired at frame %d (mode %X)%c", f, m.ram_word(0xC8F5), 10); }
			static uint64_t pq = 0;
			if (m.palette_queue_overflows != pq) { pq = m.palette_queue_overflows; fprintf(stderr, "PALQ: palette queue full, flushed (frame %d, mode %X)%c", f, m.ram_word(0xC8F5), 10); }
		}
		if (getenv("PACE"))
		{   // like the app: one emulated frame per 17.27 ms; report frames whose emulation took long
			static auto next = std::chrono::steady_clock::now();
			std::this_thread::sleep_until(next);
			next += std::chrono::microseconds(atof(getenv("PACE")) > 2 ? int(atof(getenv("PACE")) * 1000) : 17270);   // (PACE=<ms>: another frame time, e.g. a slower PC in a linked test)
			const auto t0 = std::chrono::steady_clock::now();
			m.run_frame();
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
			static double worst = 0; static int slow = 0;
			worst = std::max(worst, ms); if (ms > 6.0) slow++;
			if (const char *sm = getenv("SLOWMS"); sm && ms > atof(sm)) fprintf(stderr, "SLOW f%d %.2f ms%c", f, ms, 10);   // (SLOWMS=<ms>: each frame that took longer)
			if (f % 600 == 599) { fprintf(stderr, "PACE f%d worst %.2f ms, %d frames > 6 ms%c", f, worst, slow, 10); worst = 0; slow = 0; }
		}
		else if (const char *ft = getenv("FRAMETIMES"))
		{
			// FRAMETIMES=<from frame>: the emulation's time per frame from then on, against the machine's frame time (the
			// cabinet's budget): average, the slowest, and how many took longer than the budget, every 600 frames
			const auto t0 = std::chrono::steady_clock::now();
			m.run_frame();
			if (f >= atoi(ft))
			{
				const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), budget = 1000.0 / m.refresh_hz();
				static double sum = 0, worst = 0; static int n = 0, over = 0;
				sum += ms; n++; worst = std::max(worst, ms); over += ms > budget;
				// SLOWFRAME=<ms>: each frame that took longer, by number - what it did (video and texture memory accesses) and
				// how its main CPU ran (blocks, one-steps, parts; why the run loop was entered, as LINKSTAT counts it)
				{
					const auto &d = m.cpu_debug();
					static uint64_t last[16] = {};
					const uint64_t now[16] = {m.stat_vram_writes, m.stat_vram_reads, m.stat_tex_writes, d.jit_blocks_run, d.jit_single_run, d.recomp_part_runs, d.recomp_rep_part_runs,
					                          d.jit_linkwhy[0], d.jit_linkwhy[1], d.jit_linkwhy[2], d.jit_linkwhy[3], d.jit_linkwhy[4], d.jit_linkwhy[5], d.jit_linkwhy[6], 0, 0};
					uint64_t x[16];
					for (int i = 0; i < 16; i++) { x[i] = now[i] - last[i]; last[i] = now[i]; }
					if (const char *sf = getenv("SLOWFRAME"); sf && ms > atof(sf))
						fprintf(stderr, "SLOWFRAME f%d %.2f ms: vram writes %llu, reads %llu, texture writes %llu; blocks entered %llu, one-step %llu, parts %llu (repeat mode %llu); "
						        "run loop entries: repeat mode %llu, compared %llu, not published %llu, page written %llu, one-step %llu, other %llu, hook page %llu%c", f, ms,
						        (unsigned long long)x[0], (unsigned long long)x[1], (unsigned long long)x[2], (unsigned long long)x[3], (unsigned long long)x[4], (unsigned long long)x[5],
						        (unsigned long long)x[6], (unsigned long long)x[7], (unsigned long long)x[8], (unsigned long long)x[9], (unsigned long long)x[10], (unsigned long long)x[11],
						        (unsigned long long)x[12], (unsigned long long)x[13], 10);
				}
				if (getenv("FRAMEHASH"))
				{
					m.frame_sync();   // (with RASTERTHREAD: the picture is finished on its thread)
					// FRAMEHASH=1: a number made of each frame's picture (the comparison of two ways of drawing it)
					uint64_t hv = 1469598103934665603ull;
					for (int y = 0; y < m.screen_h(); y++) for (int x = 0; x < m.screen_w(); x++) { hv ^= m.frame_rgba()[y * MidVUnit::FRAME_STRIDE + x]; hv *= 1099511628211ull; }
					fprintf(stderr, "FRAMEHASH f%d %016llX%c", f, (unsigned long long)hv, 10);
				}
				if (getenv("VIDSTATS") && f % 120 == 0) fprintf(stderr, "VIDSTATS f%d: vram reads %llu writes %llu, palette writes %llu, texture writes %llu, quads %llu%c", f,
				                                                (unsigned long long)m.stat_vram_reads, (unsigned long long)m.stat_vram_writes, (unsigned long long)m.stat_pal_writes, (unsigned long long)m.stat_tex_writes, (unsigned long long)m.quads_last_frame, 10);
				// (FRAMEWINDOW=<frames>: a line every so many frames instead of 600)
				if (n == (getenv("FRAMEWINDOW") ? atoi(getenv("FRAMEWINDOW")) : 600) || f + 1 == frames) { fprintf(stderr, "FRAMETIMES f%d: average %.2f ms, slowest %.2f ms, %d of %d over %.2f ms%c", f, sum / n, worst, over, n, budget, 10); sum = worst = 0; n = over = 0; }
			}
		}
		else
			m.run_frame();
		if (const char *wf = getenv("WORDFIND"))
		{   // WORDFIND=f1:v1,f2:v2,... (values in hex): the RAM words that hold v1 after frame f1, v2 after f2 ... - to find a game variable
			static std::vector<std::pair<int, uint32_t>> want; static std::vector<uint32_t> cand; static bool first = true, parsed = false;
			if (!parsed) { parsed = true; for (const char *p = wf; *p;) { int fr = 0; unsigned v = 0; if (sscanf(p, "%d:%x", &fr, &v) == 2) want.push_back({fr, v}); p = strchr(p, 44); if (!p) break; p++; } }
			for (auto &w : want)
				if (w.first == f)
				{
					std::vector<uint32_t> keep;
					if (first) { for (uint32_t a = 0; a < 0x80000; a++) if (m.ram_peek(a) == w.second) keep.push_back(a); first = false; }
					else for (uint32_t a : cand) if (m.ram_peek(a) == w.second) keep.push_back(a);
					cand.swap(keep);
					fprintf(stderr, "WORDFIND f%d value %X: %zu words", f, w.second, cand.size());
					for (size_t i = 0; i < cand.size() && i < 40; i++) fprintf(stderr, " %X", cand[i]);
					fprintf(stderr, "%c", 10);
				}
		}
		if (const char *se = getenv("SHOTEVERY"))
		{   // SHOTEVERY=n SHOTFROM=f SHOTDIR=dir: a picture every n frames (survey of a whole drive)
			const int every = atoi(se), from = getenv("SHOTFROM") ? atoi(getenv("SHOTFROM")) : 0;
			if (every > 0 && f >= from && (f - from) % every == 0 && getenv("SHOTDIR"))
			{
				m.frame_sync();
				int w = m.screen_w(), h = m.screen_h();
				std::vector<uint8_t> rgb(size_t(w) * h * 3);
				for (int y = 0; y < h; y++)
					for (int x = 0; x < w; x++)
					{
						uint32_t c = m.frame_rgba()[y * MidVUnit::FRAME_STRIDE + x];
						uint8_t *d = &rgb[(size_t(y) * w + x) * 3];
						d[0] = c >> 16; d[1] = c >> 8; d[2] = c;
					}
				size_t len = 0; void *png = tdefl_write_image_to_png_file_in_memory(rgb.data(), w, h, 3, &len);
				char name[300]; std::snprintf(name, sizeof(name), "%s/f%06d.png", getenv("SHOTDIR"), f);
				if (FILE *fp = fopen(name, "wb")) { fwrite(png, 1, len, fp); fclose(fp); }
				mz_free(png);
			}
		}
		if (seq > 0 && f >= frames - seq)
		{
			m.frame_sync();
			int w = m.screen_w(), h = m.screen_h();
			std::vector<uint8_t> rgb(size_t(w) * h * 3);
			for (int y = 0; y < h; y++)
				for (int x = 0; x < w; x++)
				{
					uint32_t c = m.frame_rgba()[y * MidVUnit::FRAME_STRIDE + x];
					uint8_t *d = &rgb[(size_t(y) * w + x) * 3];
					d[0] = c >> 16; d[1] = c >> 8; d[2] = c;
				}
			size_t len = 0; void *png = tdefl_write_image_to_png_file_in_memory(rgb.data(), w, h, 3, &len);
			char name[256]; std::snprintf(name, sizeof(name), "%s_%03d.png", shot.substr(0, shot.rfind('.')).c_str(), f - (frames - seq));
			FILE *fp = fopen(name, "wb"); fwrite(png, 1, len, fp); fclose(fp);
		}
		{ static bool once = false; if (!once && m.quads_last_frame > 50) { once = true; fprintf(stderr, "first 3D frame: %d\n", f); } }
		if (getenv("VSTAT") && f % 500 == 0) { fprintf(stderr, "f%d vram r/w %llu/%llu pal %llu tex %llu quads %llu\n", f, (unsigned long long)m.stat_vram_reads, (unsigned long long)m.stat_vram_writes, (unsigned long long)m.stat_pal_writes, (unsigned long long)m.stat_tex_writes, (unsigned long long)m.quads_last_frame); }
		if (getenv("ROTLOG")) { Telemetry t; if (m.read_telemetry(t) && f >= atoi(getenv("ROTLOG"))) fprintf(stderr, "R %d wheel=%d spd=%.1f turn=%.3f yrot=%.4f vrot=%.4f drot=%.4f rot=%.4f xl=%.3f zl=%.3f\n", f, m.inputs.wheel, t.speed, t.turn, t.y_rot, t.v_rot, t.d_rot, t.over_rot, t.x_lean, t.z_lean); }
		if (const char *wr = getenv("WORLDROAD"); wr && ver == "world-2.4" && f >= atoi(wr))
		{   // WORLDROAD=<from frame>: the World 2.4 road streamer per frame (player's road piece, loaded range, look-ahead)
			const uint32_t car = m.ram_peek(0xEE0E), rd = car && car != 0xDEADBEEFu ? m.ram_peek(car + 0x50) : 0;
			const uint32_t piece = rd && rd != 0xDEADBEEFu ? m.ram_peek(rd + 0x1B) & 0xffff : 0xffff;
			// (contact: the road piece numbers of the objects found under the car's five points)
			char contact[64] = ""; int cn = 0;
			for (int k = 0; k < 5 && car && car != 0xDEADBEEFu; k++)
			{
				const uint32_t o = m.ram_peek(car + 0x21 + uint32_t(k) * 6);
				cn += std::snprintf(contact + cn, sizeof(contact) - size_t(cn), "%s%d", k ? "/" : "", o && o != 0xDEADBEEFu ? int(m.ram_peek(o + 0x1B) & 0xffff) : -1);
			}
			fprintf(stderr, "WORLDROAD f%d mode=%X piece=%u contact=%s behind(road)=%u behind(obj)=%u ahead=%u loaded=%u/%u keep=%u+%u look=%u quads=%llu\n", f, m.ram_peek(0xEBE2), piece, contact,
			        m.ram_peek(0xD582), m.ram_peek(0xD583), m.ram_peek(0xD584), m.ram_peek(0xD581), m.ram_peek(0xD59F), m.ram_peek(0xD586), m.ram_peek(0xD585), m.ram_peek(0xD58C), (unsigned long long)m.quads_last_frame);
		}
		if (const char *pk = getenv("PEEKLOG"))
		{   // PEEKLOG=every,addr,addr,...: RAM words (hex addresses) every n frames
			int every = atoi(pk);
			if (every > 0 && f % every == 0)
			{
				fprintf(stderr, "PEEK f%d", f);
				for (const char *q = strchr(pk, ','); q; q = strchr(q + 1, ','))
				{
					const uint32_t a = uint32_t(strtoul(q + 1, nullptr, 16));
					fprintf(stderr, " %08X", a >= 0xC00000 ? m.rom_word(a - 0xC00000) : m.ram_peek(a));   // (0xC00000 up: the ROM)
				}
				fprintf(stderr, "%c", 10);
			}
		}
		if (getenv("WORLDSTATE") && ver == "world-2.4" && f >= 1500 && f % 10 == 0)
		{
			const uint32_t car = m.ram_peek(0xEE0E);
			fprintf(stderr, "WORLDSTATE f%d mode=%X flags=%X car=%X speed=%.2f road=%X contact=%X phase=%X/%X motor=%d cam=%08X,%08X,%08X\n", f, m.ram_peek(0xEBE2), m.ram_peek(0xEBE3), car, c3x_to_double(m.ram_peek(car + 0x42)), m.ram_peek(car + 0x21), m.ram_peek(car + 0x3b), m.ram_peek(0xF090), m.ram_peek(0xF096), int8_t(m.wheel_motor), m.ram_peek(0xD4B7), m.ram_peek(0xD4B8), m.ram_peek(0xD4B9));
		}
		if (const char *wo = getenv("WORLDOBJ"))
		{   // WORLDOBJ=<frame>,<frame>,...: the object ids on World 2.4's active list (D50B) at those frames, with their counts
			for (const char *q = wo; q && *q; q = strchr(q, ',') ? strchr(q, ',') + 1 : nullptr)
				if (atoi(q) == f)
				{
					std::map<uint32_t, int> ids; int n = 0;
					for (uint32_t o = m.ram_peek(0xD50B); o && o != 0xDEADBEEFu && n < 6000; o = m.ram_peek(o), n++) ids[m.ram_peek(o + 0xF) & 0xffff]++;
					fprintf(stderr, "WORLDOBJ f%d mode=%X flags=%X wide-view=%d objects=%d:", f, m.ram_peek(0xEBE2), m.ram_peek(0xEBE3), int(m.world_shown()), n);
					for (const auto &[id, c] : ids) fprintf(stderr, " %04X x%d", id, c);
					fprintf(stderr, "%c", 10);
				}
		}
		if (const char *bl = getenv("BLITLOG"); bl && f >= atoi(bl))
		{   // BLITLOG=<from frame>: pixels (inside 512 x 400) and polygons given to the drawing hardware per frame
			fprintf(stderr, "BLIT f%d pixels %.0f polygons %llu%c", f, m.dbg_blit_pixels, (unsigned long long)m.dbg_blit_polygons, 10);
			m.dbg_blit_pixels = 0; m.dbg_blit_polygons = 0;
		}
		if (const char *pk = getenv("POKE"); pk && f >= (getenv("POKEFROM") ? atoi(getenv("POKEFROM")) : 0))
		{   // POKE=<hex addr>=<hex word>,...  written to RAM before every frame from POKEFROM on (test set-ups, e.g. slow opponents)
			for (const char *s = pk; *s;)
			{
				char *e = nullptr; const uint32_t a = uint32_t(strtoul(s, &e, 16));
				if (*e != 61) break;
				const uint32_t v = uint32_t(strtoul(e + 1, &e, 16));
				m.ram_poke(a, v);
				s = *e == 44 ? e + 1 : e;
				if (*e != 44) break;
			}
		}
		if (getenv("SHOWNLOG") && m.is_world())
		{   // SHOWNLOG=1 (with WM and WMPAGE): every change of "the picture is shown wide" with the game's mode and flags
			static int last = -1; const int now = int(m.world_shown());
			if (now != last) { fprintf(stderr, "SHOWN f%d wide=%d mode=%X flags=%04X%c", f, now, m.ram_peek(m.world_flags_addr() - 1), m.ram_peek(m.world_flags_addr()), 10); last = now; }
		}
		if (const char *cd = getenv("CPUDIV"))
		{   // CPUDIV=<n>,<from>,<to>: the main CPU n times slower in those frames (what a long game frame does to the game)
			int n = 1, from = 0, to = 0;
			if (sscanf(cd, "%d,%d,%d", &n, &from, &to) == 3) m.dbg_cpu_div = f >= from && f < to ? n : 1;
		}
		m.dbg_rects_all = getenv("RECTALL") != nullptr;
		if (const char *rl = getenv("RECTLOG")) m.dbg_rects = f >= atoi(rl) && f < atoi(rl) + (getenv("RECTN") ? atoi(getenv("RECTN")) : 2);   // RECTLOG=<frame>: the wide textured quads of two frames (RECTN=<n>: n frames) and the code that sent them
		if (const char *pw = getenv("PIXWHY"))
		{   // PIXWHY=<x>,<y>,<frame>: which polygon, texel and palette colour make that pixel (CPU rasterizer), for eight frames
			int x = 0, y = 0, fr = 0;
			if (sscanf(pw, "%d,%d,%d", &x, &y, &fr) == 3) { const bool on = f >= fr && f < fr + 8; m.dbg_px = on ? x : -1; m.dbg_py = on ? y : -1; }
		}
		if (const char *ll = getenv("LINKLOG"); ll && atoi(ll) > 0 && f % atoi(ll) == 0)
			fprintf(stderr, "LINK f%d linked=%d peers=%d cabinet=%d packets in %llu out %llu waiting %d%c", f, int(m.link.linked()), m.link.peers(), m.link.link_id(), (unsigned long long)m.link.frames_in, (unsigned long long)m.link.frames_out, int(m.link.waiting()), 10);
		if (const char *tl = getenv("TLOG"))
		{   // TLOG=<every>[,<from>]: everything the force feedback reads, and what it makes of it (to compare the two games)
			static FfbModern fx; static float osum = 0; static int on = 0;
			static const int every = atoi(tl), from = strchr(tl, ',') ? atoi(strchr(tl, ',') + 1) : 0;
			Telemetry t; const bool ok = m.read_telemetry(t);
			fx.frame(ok ? t : Telemetry{}, 0.0f, (float(m.inputs.wheel) - 128.0f) / 112.0f);
			for (int k = 0; k < 4; k++) { osum += fx.step(1.0 / 232.0); on++; }
			if (ok && every > 0 && f >= from && f % every == 0)
			{
				fprintf(stderr, "T f%d whl=%d spd=%.1f turn=%+.4f yrot=%+.4f vrot=%+.4f drot=%+.4f over=%+.4f slip=%+.4f skid=%.2f trac=%.2f thr=%.2f brk=%.2f rpm=%.1f gear=%d on=%X d2c=%+.0f rf=%.2f of=%.2f air=%d%d spin=%d bump=%d wreck=%d yv=%+.1f/%+.1f/%+.1f/%+.1f/%+.1f dy=%.1f/%.1f xl=%+.3f zl=%+.3f hits=%u/%u/%u/%u/%u car=%u out=%+.3f terr=%+.3f dyl=%.1f vib=%.2f%c",
				        f, m.inputs.wheel, t.speed, t.turn, t.y_rot, t.v_rot, t.d_rot, t.over_rot, fx.slip(), t.skid, t.traction, t.throttle, t.brake, t.rpm, t.gear, t.onroad, t.dist_to_center,
				        t.road_friction, t.offroad_friction, t.air_front, t.air_rear, t.spin, t.bump, t.wreck, t.susp_yv[0], t.susp_yv[1], t.susp_yv[2], t.susp_yv[3], t.susp_yv[4], t.susp_dy[1], t.susp_dy[3],
				        t.x_lean, t.z_lean, t.hits_light, t.hits_object, t.hits_wall, t.hits_animal, t.hits_hard, t.car_hits, osum / float(std::max(1, on)), fx.terrain(), t.susp_dy[2], fx.vibration(), 10);
				if (t.game_force)   // (Off Road Challenge: the truck's own values and the ground)
					fprintf(stderr, "TO f%d lat=%+.1f long=%+.1f latv=%+.1f contact=%d front travel %+.1f / %+.1f ground amp=%.2f hz=%.0f grain=%.2f drag=%.2f pull=%+.2f force=%+.3f%c", f, t.lat_acc, t.long_acc, t.lat_vel, t.contact, t.susp_dy[2], t.susp_dy[1],
					        t.surf_amp, t.surf_hz, t.surf_grain, t.surf_drag, t.surf_pull, osum / float(std::max(1, on)), 10);
				osum = 0; on = 0;
			}
		}
		if (getenv("SHAKELOG"))
		{   // SHAKELOG=1: per vblank of a race what the cabinet's wheel motor is made of (input/wheel_shake.h) and asked for, weak / normal / strong
			static WheelShake ws[3]; static ShakeStrength st[3]; static const bool named = ShakeStrength::named("weak", st[0]) && ShakeStrength::named("normal", st[1]) && ShakeStrength::named("strong", st[2]); (void)named;
			Telemetry t; const bool ok = !m.in_attract() && m.read_telemetry(t); const int motor = int8_t(m.wheel_motor); float v[3];
			for (int i = 0; i < 3; i++) v[i] = ws[i].tick(st[i], ok, t, motor);
			if (ok) fprintf(stderr, "SH %d motor=%d spd=%.0f skid=%.2f on=%X air=%d%d surf=%.2f spin=%d wreck=%d light=%u obj=%u wall=%u animal=%u hard=%u car=%u acc=%.1f/%.1f contact=%d | %.2f %.2f %.2f\n", f, motor, t.speed, t.skid, t.onroad, t.air_front, t.air_rear, t.surf_amp, t.spin, t.wreck,
			                t.hits_light, t.hits_object, t.hits_wall, t.hits_animal, t.hits_hard, t.car_hits, t.lat_acc, t.long_acc, t.contact, v[0], v[1], v[2]);
		}
		if (getenv("FFBTEST"))
		{
			static FfbModern fx; static float mx = 0, sum2 = 0, sum1 = 0; static int n = 0, kicks = 0;
			Telemetry t; bool ok = m.read_telemetry(t);
			Telemetry sample = ok ? t : Telemetry{};
			sample.world = m.is_world();
			fx.frame(sample, float(int8_t(m.in_attract() ? uint8_t(0) : m.wheel_motor)) / 126.0f, (float(m.inputs.wheel) - 128.0f) / 112.0f);
			for (int k = 0; k < 4; k++) { float o = fx.step(1.0 / 232.0); mx = std::max(mx, std::fabs(o)); sum2 += o * o; sum1 += o; n++; }
			if (f % atoi(getenv("FFBTEST")) == 0 && (ok || m.is_world())) { fprintf(stderr, "FFB f%d valid=%d wheel=%d motor=%d spd=%.0f slip=%.3f onroad=%X mean=%+.2f max=%.2f rms=%.3f vib=%.2f terrain=%+.2f air=%d%d spin=%d wreck=%d\n", f, int(ok), m.inputs.wheel, int8_t(m.wheel_motor), t.speed, fx.slip(), t.onroad, sum1 / std::max(1, n), mx, std::sqrt(sum2 / std::max(1, n)), fx.vibration(), fx.terrain(), t.air_front, t.air_rear, t.spin, t.wreck); mx = 0; sum2 = 0; sum1 = 0; n = 0; }
			(void)kicks;
		}
		if (getenv("SWAPLOG"))
		{   // share of vblanks in which a new picture was drawn (all screens), per 120 frames
			static uint64_t last = 0;
			if (f % 120 == 119) { fprintf(stderr, "SWAP f%d mode=%X gov=%u groups=%u flips %d/120%c", f, m.ram_word(0xC8F5), m.ram_word(0xC961), m.ram_word(0xE49C), int(m.page_flips - last), 10); last = m.page_flips; }
		}
		if (getenv("NFLOG"))
		{   // histogram of NFRAMES (vblanks per game frame) in races, printed every 600 frames
			static uint32_t nf_addr = 0; static int hist[5] = {}; static uint32_t last_inf = 0;
			if (!nf_addr)
				for (uint32_t i = 2; i + 1 < 0x20000 && !nf_addr; i++)
				{
					uint32_t a = m.ram_word(i), b = m.ram_word(i + 1), c = m.ram_word(i - 2);
					if ((a & 0xffff0000u) == 0x15210000u && (b & 0xffff0000u) == 0x15200000u && c == (0x08200000u | (a & 0xffff))) nf_addr = b & 0xffff;
				}
			Telemetry t;
			if (nf_addr && m.read_telemetry(t))
			{
				// count each game frame once: the per-frame step of a moving car changes when a new frame ran
				static float lastspd = -1; static int same = 0;
				uint32_t nf = m.ram_word(nf_addr);
				if (t.speed != lastspd) { hist[std::min<uint32_t>(nf, 4)]++; lastspd = t.speed; }
				(void)same; (void)last_inf;
			}
			if (f % 600 == 599 && nf_addr && getenv("NFLOG")) fprintf(stderr, "CATCHUP %llu finished, %llu late%c", (unsigned long long)m.catchups, (unsigned long long)m.catchup_fails, 10);
		if (f % 600 == 599 && nf_addr) { fprintf(stderr, "FRAMRATE=%u ", m.ram_word(0xC961)); fprintf(stderr, "NFRAMES hist 1:%d 2:%d 3:%d 4+:%d%c", hist[1], hist[2], hist[3], hist[4], 10); for (int &h : hist) h = 0; }
		}
		if (getenv("HITLOG"))
		{   // another car's hits: the side it was measured on (Telemetry::car_hit_side) against which way the player's car was
			// pushed - its direction of travel a few frames later against where it was heading before (positive: to the left).
			// A hit from the right must push the car to the left: "agree" (17 December 2026, the force feedback's direction).
			static float vr[16]; static int n = 0, due = -1, agree = 0, against = 0; static uint32_t hits = 0; static float side = 0;
			Telemetry t;
			// ...and the turns about itself the force feedback takes for a spin (FfbModern::rotating): each one's start, and
			// how many pictures had it with and without the game's own spin flag
			static FfbModern fx; static bool was_rot = false; static int rot_frames = 0, flagged = 0, unflagged_rot = 0;
			{
				const bool ok = m.read_telemetry(t);
				fx.frame(ok ? t : Telemetry{}, 0.0f, (float(m.inputs.wheel) - 128.0f) / 112.0f);
				for (int k = 0; k < 4; k++) fx.step(1.0 / 232.0);
				if (ok && fx.rotating()) { rot_frames++; if (!t.spin) unflagged_rot++; }
				if (ok && t.spin) flagged++;
				if (ok && fx.rotating() && !was_rot) fprintf(stderr, "ROTATE f%d spd=%.0f drot=%+.3f slip=%+.2f spin=%d%c", f, t.speed, t.d_rot, fx.slip(), t.spin, 10);
				was_rot = ok && fx.rotating();
				if (f % 5000 == 4999) fprintf(stderr, "ROTSUM f%d rotating %d pictures (of them without the game's flag %d), flagged %d%c", f, rot_frames, unflagged_rot, flagged, 10);
			}
			if (m.read_telemetry(t))
			{
				vr[n % 16] = t.v_rot; n++;
				if (t.car_hits != hits && due < 0 && n > 12 && t.car_hit_side != 0 && t.car_hit_lat > 0.4f) { due = n + 12; side = t.car_hit_side; }
				hits = t.car_hits;
				if (due >= 0 && n == due)
				{
					auto at = [&](int k) { return vr[((k % 16) + 16) % 16]; };
					const int h = due - 12;   // (the hit's sample is h - 1)
					const float trend = std::remainder(at(h - 2) - at(h - 10), 6.2831853f) / 8.0f;
					const float moved = std::remainder(at(n - 1) - at(h - 2), 6.2831853f) - trend * float(n - 1 - (h - 2));
					if (std::fabs(moved) > 0.004f) ((moved > 0) == (side > 0) ? agree : against)++;
					fprintf(stderr, "HITSIDE f%d side %+.0f travel moved %+.4f rad (left +)  agree %d against %d%c", f, side, moved, agree, against, 10);
					due = -1;
				}
			}
			else { n = 0; due = -1; }
		}
		if (getenv("COLLOG"))
		{   // object hits and spins, with the modern force feedback's output over the frame
			static Telemetry pt; static FfbModern fx; Telemetry t;
			bool ok = m.read_telemetry(t);
			fx.frame(ok ? t : Telemetry{}, 0.0f, (float(m.inputs.wheel) - 128.0f) / 112.0f);
			float mn = 1, mx = -1;
			for (int k = 0; k < 4; k++) { float o = fx.step(1.0 / 232.0); mn = std::min(mn, o); mx = std::max(mx, o); }
			if (ok)
			{
				bool ch = t.spin != pt.spin || t.hits_light != pt.hits_light || t.hits_object != pt.hits_object || t.hits_wall != pt.hits_wall;
				static int show = 0;
				if (ch) show = 40;
				if (show > 0) { show--; fprintf(stderr, "C %d spd=%.1f hits=%u/%u/%u spin=%d drot=%+.4f yrot=%+.3f vrot=%+.3f ffb=%+.2f..%+.2f%c", f, t.speed, t.hits_light, t.hits_object, t.hits_wall, t.spin, t.d_rot, t.y_rot, t.v_rot, mn, mx, 10); }
				pt = t;
			}
		}
		if (const char *pp = getenv("PCPROF"))
		{   // PCPROF=<prefix> (a build with C3X_PROFILE): where the emulated CPU's instructions go. <prefix>_frames.csv: one line
			// per game picture of a race with the instructions it took; <prefix>_all.txt: instructions by address over all of
			// them; PCDUMP=<picture>,<picture>..: <prefix>_<picture>.txt, the same for single pictures.
			// PCTAG=<pc>,<lo>,<hi> (hex): the instructions in [lo, hi) also by the class of the object being displayed (columns c0..c15)
			static uint64_t *tags = nullptr;
			static FILE *pf = nullptr; static uint64_t flips = ~0ull, quads = 0; static std::vector<uint64_t> all; static std::vector<uint64_t> want; static int vbl = 0;
			uint64_t *other = nullptr;
			if (uint32_t *h = m.cpu_pc_hits(&other))
			{
				if (!pf)
				{
					pf = fopen((std::string(pp) + "_frames.csv").c_str(), "w");
					if (const char *tg = getenv("PCTAG"))
					{
						unsigned a = 0, lo = 0, hi = 0;
						if (sscanf(tg, "%x,%x,%x", &a, &lo, &hi) == 3) tags = m.cpu_tag_hits(a, lo, hi);
					}
					fprintf(pf, "picture,vblank,vblanks,mode,instructions,outside,polygons");
					if (tags) for (int k = 0; k < 16; k++) fprintf(pf, ",c%d", k);
					fprintf(pf, "%c", 10);
					if (tags) std::fill(tags, tags + 16, 0ull);
					all.assign(0x20000, 0);
					if (const char *d = getenv("PCDUMP")) for (const char *q = d; *q;) { want.push_back(uint64_t(atoll(q))); q = strchr(q, ','); if (!q) break; q++; }
					flips = m.page_flips;
					std::fill(h, h + 0x20000, 0u); *other = 0;
				}
				vbl++;
				quads += m.quads_last_frame;
				if (m.page_flips != flips)
				{
					const uint32_t mode = m.ram_word(0xC8F5);
					if (m.is_world() ? m.world_shown() : ((mode & 0xf) == 4 && (mode & 0x200)))
					{
						uint64_t sum = 0;
						for (int i = 0; i < 0x20000; i++) { sum += h[i]; all[size_t(i)] += h[i]; }
						fprintf(pf, "%llu,%d,%d,%X,%llu,%llu,%llu", (unsigned long long)m.page_flips, f, vbl, mode, (unsigned long long)sum, (unsigned long long)*other, (unsigned long long)quads);
						if (tags) for (int k = 0; k < 16; k++) fprintf(pf, ",%llu", (unsigned long long)tags[k]);
						fprintf(pf, "%c", 10);
						if (std::find(want.begin(), want.end(), m.page_flips) != want.end())
							if (FILE *df = fopen((std::string(pp) + "_" + std::to_string(m.page_flips) + ".txt").c_str(), "w"))
							{
								for (int i = 0; i < 0x20000; i++) if (h[i]) fprintf(df, "%05X %u%c", i, h[i], 10);
								fclose(df);
							}
					}
					flips = m.page_flips; vbl = 0; quads = 0;
					if (tags) std::fill(tags, tags + 16, 0ull);
					std::fill(h, h + 0x20000, 0u); *other = 0;
				}
				if (f == frames - 1)
				{
					if (FILE *af = fopen((std::string(pp) + "_all.txt").c_str(), "w"))
					{
						for (int i = 0; i < 0x20000; i++) if (all[size_t(i)]) fprintf(af, "%05X %llu%c", i, (unsigned long long)all[size_t(i)], 10);
						fclose(af);
					}
					fclose(pf);
				}
			}
		}
		if (const char *sl = getenv("STATELOG"))
		{   // STATELOG=<file>: the machine's state every STATEEVERY (default 250) frames, to compare runs: emulated cycles,
			// instructions executed, vblanks, game pictures, timers, random number, the player's car, and hashes of the RAM
			static FILE *sf = nullptr; static uint32_t rand_addr = 0, gtime_addr = 0; static int every = 250;
			if (!sf)
			{
				sf = fopen(sl, "w");
				if (getenv("STATEEVERY")) every = std::max(1, atoi(getenv("STATEEVERY")));
				for (uint32_t i = 0; i + 3 < 0x20000 && (!rand_addr || !gtime_addr); i++)
				{
					// RANDOM: LDI @RAND,R0 / LDI R0,R1 / LSH 1,R0     and the interrupt: LDF @FLOAT_TIK,R0 / ADDF @GAME_TIMER,R0 / STF R0,@GAME_TIMER
					if (!rand_addr && (m.ram_word(i) & 0xffff0000u) == 0x08200000u && m.ram_word(i + 1) == 0x08010000u && m.ram_word(i + 2) == 0x09E00001u) rand_addr = m.ram_word(i) & 0xffff;
					if (!gtime_addr && (m.ram_word(i) & 0xffff0000u) == 0x07200000u && (m.ram_word(i + 1) & 0xffff0000u) == 0x01A00000u &&
					    m.ram_word(i + 2) == (0x14200000u | (m.ram_word(i + 1) & 0xffff))) gtime_addr = m.ram_word(i + 1) & 0xffff;
				}
				if (sf) fprintf(sf, "frame,cycles,instr,instr_extra,flips,mode,inframes,nframes,rand,game_timer,countdown,car_x,car_y,car_z,speed,dist,hash_bss,hash_ram1,hash_cars%c", 10);
			}
			if (sf && f % every == 0)
			{
				auto fnv = [&](uint32_t from, uint32_t to) { uint64_t h = 1469598103934665603ull; for (uint32_t a = from; a < to; a++) { h ^= m.ram_peek(a); h *= 1099511628211ull; } return h; };
				const uint32_t blk = m.ram_word(0xE8A8);
				auto cf = [&](int o) { return blk ? c3x_to_double(m.ram_peek(blk + uint32_t(o))) : 0.0; };
				fprintf(sf, "%d,%llu,%llu,%llu,%llu,%X,%u,%u,%08X,%.6f,%d,%.3f,%.3f,%.3f,%.4f,%.2f,%016llX,%016llX,%016llX%c", f, (unsigned long long)m.cycles_total(),
				        (unsigned long long)m.instr_total, (unsigned long long)m.instr_extra, (unsigned long long)m.page_flips, m.ram_word(0xC8F5), m.ram_word(0xC960), m.ram_word(0xC95F),
				        rand_addr ? m.ram_word(rand_addr) : 0, gtime_addr ? c3x_to_double(m.ram_word(gtime_addr)) : 0.0, int(m.ram_word(0xE634)), cf(0), cf(1), cf(2), cf(38), cf(39),
				        (unsigned long long)fnv(0xC8F0, 0x20000), (unsigned long long)fnv(0x400000, 0x420000), (unsigned long long)fnv(0xE8A8, 0xF400), 10);
				fflush(sf);
			}
		}
		if (getenv("SURFLOG"))
		{   // what the car drives on: every change of CAR_ONROAD (object id of the piece under the car), with the frictions and bumps
			static int last = -1, lastbump = 0; Telemetry t;
			if (m.read_telemetry(t))
			{
				if (t.onroad != last) { fprintf(stderr, "S %d onroad=%X spd=%.0f d2c=%.0f rdfr=%.3f offr=%.3f trac=%.3f%c", f, t.onroad, t.speed, t.dist_to_center, t.road_friction, t.offroad_friction, t.traction, 10); last = t.onroad; }
				if (t.bump != lastbump) { if (t.bump) fprintf(stderr, "B %d bump=%d onroad=%X spd=%.0f%c", f, t.bump, t.onroad, t.speed, 10); lastbump = t.bump; }
			}
		}
		if (const char *tl = getenv("TELEMLOG")) { Telemetry t; if (m.read_telemetry(t) && f % atoi(tl) == 0) fprintf(stderr, "T %d spd=%.2f skid=%.2f thr=%.2f brk=%.2f turn=%.3f trac=%.2f rpm=%.1f yv=%.3f xm=%.3f zm=%.3f xl=%.3f zl=%.3f d2c=%.1f road=%d onroad=%d bump=%d spin=%d air=%d/%d gear=%d yv0=%.2f dy0=%.2f poly=%d\n", f, t.speed, t.skid, t.throttle, t.brake, t.turn, t.traction, t.rpm, t.y_vel, t.x_mom, t.z_mom, t.x_lean, t.z_lean, t.dist_to_center, (int)t.road_friction, t.onroad, t.bump, t.spin, t.air_front, t.air_rear, t.gear, t.susp_yv[0], t.susp_dy[0], t.road_poly[0]); }
		if (getenv("REPLACE") && f % 600 == 0 && f) { fprintf(stderr, "REPL f%d replaced %llu of %llu textured polygons (found by content %llu, %.1f ms, longest %.2f ms)%c", f, (unsigned long long)m.texrepl.stat_hit, (unsigned long long)(m.texrepl.stat_hit + m.texrepl.stat_miss), (unsigned long long)m.texrepl.stat_found, m.texrepl.stat_search_ns / 1e6, m.texrepl.stat_search_max_ns / 1e6, 10); m.texrepl.stat_hit = m.texrepl.stat_miss = m.texrepl.stat_found = m.texrepl.stat_search_ns = m.texrepl.stat_search_max_ns = 0; }
		if (f % 60 == 0) fprintf(stderr, "frame %d free=%d mode=%X pc=%06X quads=%llu (frame before %llu) vis=%dx%d\n", f, m.free_objects(), m.ram_word(0xC8F5) | (m.ram_word(0xE49C) << 16), m.cpu_pc(), (unsigned long long)m.quads_last_frame, (unsigned long long)m.quads_frame_before, m.screen_w(), m.screen_h());
	}
	if (const uint64_t *h = m.cpu_hits()) { std::vector<std::pair<uint64_t, int>> v; uint64_t tot = 0; for (int i = 0; i < 2048; i++) { v.push_back({h[i], i}); tot += h[i]; } std::sort(v.rbegin(), v.rend()); fprintf(stderr, "OPS total %llu%c", (unsigned long long)tot, 10); for (int i = 0; i < 2048 && v[i].first > 0; i++) fprintf(stderr, "OP %03X %llu (%.1f%%)%c", v[i].second, (unsigned long long)v[i].first, 100.0 * v[i].first / double(tot), 10); }
	if (m.quad_stats && m.poly_race_frames)
	{
		const MidVUnit::PolyFrame &p = m.poly_race;
		const double n = double(m.poly_race_frames), wm = double(m.rom_patches.wide_margin);
		static const char *const nm[MidVUnit::kShapes] = {"rectangle", "triangle", "convex quad", "concave quad", "bowtie", "degenerate"};
		fprintf(stderr, "QUADSTAT %llu race pictures, %.0f polygons per picture%c", (unsigned long long)m.poly_race_frames, double(p.quads) / n, 10);
		for (int k = 0; k < MidVUnit::kShapes; k++)
			fprintf(stderr, "QUADSTAT   %-13s %5.1f %% of the polygons, %5.1f %% of the rectangles' pixels, fills %5.1f %% of its rectangles%c", nm[k], 100.0 * p.shape[k] / std::max(1u, p.quads),
			        100.0 * p.shape_box[k] / std::max(1.0, p.box[0]), 100.0 * p.shape_cover[k] / std::max(1.0, p.shape_box[k]), 10);
		std::vector<float> e = m.poly_eff;
		std::sort(e.begin(), e.end());
		for (int si = 0; si < MidVUnit::kStatScales; si++)
		{
			const int s = MidVUnit::kStatScale[si];
			const double screen = (512.0 + 2.0 * wm) * 400.0 * s * s;
			fprintf(stderr, "QUADSTAT   %dx: per picture %.2f Mpx of rectangles (%.2f screens), %.2f Mpx of polygons, %.2f Mpx discarded; polygons / rectangles %.1f %%%c", s,
			        p.box[si] / n / 1e6, p.box[si] / n / screen, p.cover[si] / n / 1e6, (p.box[si] - p.cover[si]) / n / 1e6, 100.0 * p.cover[si] / std::max(1.0, p.box[si]), 10);
		}
		fprintf(stderr, "QUADSTAT   efficiency per picture at 6x: min %.1f %%, 5th percentile %.1f %%, median %.1f %%, max %.1f %%%c", 100.0 * e.front(), 100.0 * e[e.size() / 20], 100.0 * e[e.size() / 2], 100.0 * e.back(), 10);
	}
	if (m.poly_log) fclose(m.poly_log);
	if (getenv("PROFILE")) prof.stop_and_report(getenv("PROFILE_TOP") ? atoi(getenv("PROFILE_TOP")) : 40);
	if (getenv("CPUTIME")) fprintf(stderr, "CPUTIME main cpu %.1f ms, dsp %.1f ms over %d frames (%.3f ms/frame)%c", m.perf_cpu_ms, m.perf_dcs_ms, frames, m.perf_cpu_ms / frames, 10);
	if (getenv("CPUTIME") && m.dcs()) fprintf(stderr, "DCS translated: %d, blocks made %llu, instructions interpreted %llu%c", int(m.dcs()->cpu_debug().jit_enabled), (unsigned long long)m.dcs()->cpu_debug().jit_compiled, (unsigned long long)m.dcs()->cpu_debug().jit_interpreted, 10);
	if (getenv("CPUTIME")) fprintf(stderr, "blocks entered from the run loop: %llu, one-step %llu; parts of recompiled blocks run %llu, %llu of them in repeat mode%c", (unsigned long long)m.cpu_debug().jit_blocks_run, (unsigned long long)m.cpu_debug().jit_single_run,
	                               (unsigned long long)m.cpu_debug().recomp_part_runs, (unsigned long long)m.cpu_debug().recomp_rep_part_runs, 10);
	if (getenv("LINKSTAT")) { const uint64_t *w = m.cpu_debug().jit_linkwhy; fprintf(stderr, "run loop entries: repeat mode %llu, compared block %llu, not published %llu, page written %llu, one-step %llu, other %llu, hook page %llu%c", (unsigned long long)w[0], (unsigned long long)w[1], (unsigned long long)w[2], (unsigned long long)w[3], (unsigned long long)w[4], (unsigned long long)w[5], (unsigned long long)w[6], 10); }
	if (getenv("CPUTIME") && m.cpu_debug().jit_stats)
	{
		const uint64_t *ji = m.cpu_debug().jit_interp;
		if (m.sync_frames) fprintf(stderr, "native schedule: %llu vblanks, %llu of them without reaching a wait%c", (unsigned long long)m.sync_frames, (unsigned long long)m.sync_unheld, 10);
		fprintf(stderr, "interpreted: outside %llu, nothing %llu, no room %llu, changed %llu, trace %llu, delay slots %llu%c", (unsigned long long)ji[0], (unsigned long long)ji[1], (unsigned long long)ji[2], (unsigned long long)ji[3], (unsigned long long)ji[4], (unsigned long long)ji[5], 10);
	}
	if (const DcsWorker *w = m.dcs_worker_debug())
		fprintf(stderr, "sound worker: %llu events on the main thread, %llu on the worker; %llu drains, %llu of them a full ring%c", (unsigned long long)w->stat_main_items,
		        (unsigned long long)w->stat_worker_items, (unsigned long long)w->stat_drains, (unsigned long long)w->stat_full_drains, 10);
	m.frame_sync();   // (the threads' last picture and sound, RASTERTHREAD / DCSTHREAD=3)
	if (getenv("CPUTIME") && m.cpu_debug().jit_enabled)
		fprintf(stderr, "JIT ahead: %u blocks in %.1f ms%c", m.cpu_debug().jit_ahead, m.cpu_debug().jit_ahead_ms, 10);
	if (getenv("CPUTIME") && m.cpu_debug().jit_stats && m.cpu_debug().jit_insts_run)
		fprintf(stderr, "JIT instructions run in blocks: %llu, by a handler call %llu (%.1f %%), written out %.1f %%%c", (unsigned long long)m.cpu_debug().jit_insts_run, (unsigned long long)m.cpu_debug().jit_calls_run,
		        100.0 * double(m.cpu_debug().jit_calls_run) / double(m.cpu_debug().jit_insts_run), 100.0 - 100.0 * double(m.cpu_debug().jit_calls_run) / double(m.cpu_debug().jit_insts_run), 10);
		fprintf(stderr, "JIT %llu blocks compiled while running, %llu blocks run%c", (unsigned long long)m.cpu_debug().jit_compiled, (unsigned long long)m.cpu_debug().jit_blocks_run, 10);
		{ const uint64_t *l = m.cpu_debug().jit_late; fprintf(stderr, "  of them in the program RAM %llu, outside it %llu, one-step %llu; compiled again for a repeat block %llu%c", (unsigned long long)l[0], (unsigned long long)l[1], (unsigned long long)l[2], (unsigned long long)l[3], 10); }
	if (getenv("CPUTIME") && m.cpu_debug().jit_enabled)
		fprintf(stderr, "JIT blocks from the recompiled program: %llu, runs of their instructions %llu%s%c", (unsigned long long)(m.cpu_debug().recomp_used + m.cpu_debug().recomp_used_total),
		        (unsigned long long)m.cpu_debug().recomp_parts, c3x_recomp_sets() ? "" : " (none in this program)", 10);
	if (m.cpu_debug().jit_static && c3x_recomp_sets())
	{
		fprintf(stderr, "module checked against the program in memory: %u words of code, %u without a block of the module", m.cpu_debug().recomp_checked, m.cpu_debug().recomp_unbacked);
		for (uint32_t i = 0; i < m.cpu_debug().recomp_unbacked && i < 8; i++) fprintf(stderr, " %06X", m.cpu_debug().recomp_unbacked_pc[i]);
		fprintf(stderr, "; of the words the settings changed, %u", m.cpu_debug().recomp_unbacked_patched);
		for (uint32_t i = 0; i < m.cpu_debug().recomp_unbacked_patched && i < 8; i++) fprintf(stderr, " %06X", m.cpu_debug().recomp_unbacked_patched_pc[i]);
		fprintf(stderr, "%c", 10);
	}
	if (m.cpu_debug().recomp_stopped) fprintf(stderr, "STOPPED: the main program has no recompiled code at %06X%c", m.cpu_debug().recomp_stop_pc, 10);
	if (m.dcs() && m.dcs()->cpu_debug().recomp_stopped) fprintf(stderr, "STOPPED: the sound program has no recompiled code at %04X%c", m.dcs()->cpu_debug().recomp_stop_pc, 10);
	if (getenv("CPUTIME") && m.cpu_debug().jit_stats && c3x_recomp_sets())
		fprintf(stderr, "JIT blocks entered that the translator made at run time: %llu of %llu (%llu instructions of %llu)%c", (unsigned long long)m.cpu_debug().jit_translated_run,
		        (unsigned long long)m.cpu_debug().jit_blocks_run, (unsigned long long)m.cpu_debug().jit_translated_insts, (unsigned long long)m.cpu_debug().jit_insts_run, 10);
	if (getenv("CPUTIME") && m.dcs())
		fprintf(stderr, "DCS blocks from the recompiled program: %llu, runs of their instructions %llu, made by the translator %llu%c", (unsigned long long)m.dcs()->cpu_debug().recomp_used,
		        (unsigned long long)m.dcs()->cpu_debug().recomp_parts, (unsigned long long)m.dcs()->cpu_debug().jit_translated, 10);
	if (dcs_missed.size())
	{
		fprintf(stderr, "recompiled sound program: no block for (address, s: one-step, length, loop ends, first instruction):");
		for (size_t i = 0; i + 3 < dcs_missed.size() && i < 800; i += 4) fprintf(stderr, " %X%s/%u/%X/%06X", dcs_missed[i] & 0xffff, dcs_missed[i] >> 31 ? "s" : "", dcs_missed[i + 1], dcs_missed[i + 2], dcs_missed[i + 3]);
		fprintf(stderr, "%c", 10);
	}
	if (const char *nh = getenv("NATIVEHASH"))
	{   // NATIVEHASH=<hex address>,<words>[;...]: the hash of a stretch of the program, as c3x_native.ipp wants it
		for (const char *q = nh; q && *q;)
		{
			unsigned a = 0, n = 0;
			if (sscanf(q, "%x,%u", &a, &n) == 2) fprintf(stderr, "NATIVEHASH %06X %u words: 0x%016llXull%c", a, n, (unsigned long long)m.cpu_debug().native_hash(a, n), 10);
			q = strchr(q, ';'); if (q) q++;
		}
	}
	if (getenv("CPUTIME") || getenv("NATIVECHECK"))
	{
		const uint64_t *nr = m.cpu_debug().native_runs;
		fprintf(stderr, "hand-written routines: %d in the program; calls %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu; differences from the program's code %llu%s%c", m.native_routines_found,
		        (unsigned long long)nr[1], (unsigned long long)nr[2], (unsigned long long)nr[3], (unsigned long long)nr[4], (unsigned long long)nr[5], (unsigned long long)nr[6], (unsigned long long)nr[7], (unsigned long long)nr[8], (unsigned long long)nr[9], (unsigned long long)nr[10], (unsigned long long)nr[11], (unsigned long long)nr[12], (unsigned long long)nr[13],
		        (unsigned long long)m.cpu_debug().native_mismatch, m.cpu_debug().native_check ? " (every call checked)" : " (not checked: NATIVECHECK=1)", 10);
	}
	if (m.depth_stats)
	{
		std::vector<float> v;
		for (float f : m.depth_far_seen) if (f > 0) v.push_back(f);
		std::sort(v.begin(), v.end());
		fprintf(stderr, "DEPTHSTAT %llu polygons of the 3D world, %llu with a depth (%.1f %%); pictures with one %zu", (unsigned long long)m.depth_quads, (unsigned long long)m.depth_hits,
		        m.depth_quads ? 100.0 * double(m.depth_hits) / double(m.depth_quads) : 0.0, v.size());
		fprintf(stderr, "; corners that do not belong together (one more than 3 times as far as another) in %llu", (unsigned long long)m.depth_odd);
		if (!v.empty()) fprintf(stderr, "; their farthest polygon: median %.0f, 90 %% %.0f, 99 %% %.0f, max %.0f", v[v.size() / 2], v[v.size() * 9 / 10], v[v.size() * 99 / 100], v.back());
		fprintf(stderr, "%c", 10);
	}
	static std::vector<std::vector<uint32_t>> recomp_images;
	if (getenv("RECOMP_OUT")) { m.cpu_debug().recomp_variable = m.patch_sites(); recomp_images = m.patch_images(); m.cpu_debug().recomp_images = &recomp_images; }
	if (recomp_missed.size())
	{
		// (bit 30: an entry of the run loop into a translated block - the ones that matter; the others were only made)
		std::vector<uint32_t> ran;
		for (uint32_t a : recomp_missed) if (a & 0x40000000u) ran.push_back(a & 0xffffff);
		recomp_missed.erase(std::remove_if(recomp_missed.begin(), recomp_missed.end(), [](uint32_t a) { return (a & 0x40000000u) != 0; }), recomp_missed.end());
		std::sort(recomp_missed.begin(), recomp_missed.end());
		fprintf(stderr, "recompiled program: no block for %zu translations:", recomp_missed.size());
		for (size_t i = 0; i < recomp_missed.size() && i < 400; i++) fprintf(stderr, " %X%s", recomp_missed[i] & 0xffffff, recomp_missed[i] >> 31 ? "s" : "");
		fprintf(stderr, "%c", 10);
		std::sort(ran.begin(), ran.end());
		fprintf(stderr, "of them entered by the run loop (JITSTAT=1), with the number of entries:");
		for (size_t i = 0; i < ran.size();) { size_t j = i; while (j < ran.size() && ran[j] == ran[i]) j++; fprintf(stderr, " %X:%zu", ran[i], j - i); i = j; }
		fprintf(stderr, "%c", 10);
	}
	if (const char *ro = getenv("RECOMP_OUT"))
	{
		m.cpu_debug().recomp_follow();
		if (m.dcs()) m.dcs()->cpu_debug().recomp_follow();
		if (!m.cpu_debug().recomp_write(ro, getenv("RECOMP_NAME") ? getenv("RECOMP_NAME") : ver.c_str(), getenv("RECOMP_PARTS") ? atoi(getenv("RECOMP_PARTS")) : 8)) { fprintf(stderr, "recompiler: nothing written to %s%c", ro, 10); return 3; }
		if (m.dcs() && !m.dcs()->cpu_debug().recomp_write((std::string(ro) + "_dcs").c_str(), getenv("RECOMP_NAME") ? getenv("RECOMP_NAME") : ver.c_str(), getenv("RECOMP_DCS_PARTS") ? atoi(getenv("RECOMP_DCS_PARTS")) : 2)) { fprintf(stderr, "recompiler: no sound program written to %s_dcs%c", ro, 10); return 3; }
	}
	if (!dcs_hist.empty() && m.dcs())
	{
		uint64_t tot = 0; std::vector<std::pair<uint64_t, int>> v;
		for (int i = 0; i < 0x4000; i++) { tot += dcs_hist[i]; v.push_back({dcs_hist[i], i}); }
		std::sort(v.rbegin(), v.rend());
		fprintf(stderr, "DCS %llu instructions over %d frames (%.0f per frame)%c", (unsigned long long)tot, frames, double(tot) / frames, 10);
		for (int i = 0; i < 60 && v[i].first; i++)
			fprintf(stderr, "DCS %04X %06X %5.2f %%%c", v[i].second, m.dcs()->program_word(uint32_t(v[i].second)), 100.0 * double(v[i].first) / double(tot), 10);
		// by runs of addresses: how much of the time is in how few places
		uint64_t acc = 0; int n = 0;
		for (; n < 0x4000 && acc < tot * 9 / 10; n++) acc += v[n].first;
		fprintf(stderr, "DCS 90 %% of the instructions are at %d addresses%c", n, 10);
		fprintf(stderr, "DCS wait loop instructions not executed: %llu%c", (unsigned long long)m.dcs()->cpu_debug().wait_skipped, 10);
	}
	if (getenv("RAMUSE")) m.debug_ram_usage();
	if (const char *path = getenv("RAMDUMP"))
	{
		FILE *file = fopen(path, "wb");
		if (!file) return 2;
		for (uint32_t a = 0; a < 0x20000; ++a) { uint32_t v = m.ram_peek(a); fwrite(&v, 4, 1, file); }
		fclose(file);
	}
	if (const char *path = getenv("IRAMDUMP"))   // the CPU's own RAM, 809800-809FFF (tools/romdis reads it with IRAMBASE)
	{
		FILE *file = fopen(path, "wb");
		if (!file) return 2;
		for (uint32_t a = 0x809800; a < 0x80A000; ++a) { uint32_t v = m.ram_peek(a); fwrite(&v, 4, 1, file); }
		fclose(file);
	}
	if (getenv("CPUTIME"))
	{
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wall0).count();
		fprintf(stderr, "WALL %.1f ms over %d frames (%.3f ms/frame)%c", ms, frames, ms / frames, 10);
	}
	if (getenv("REPLMISS")) m.texrepl.report_misses(stderr, 40);
	if (getenv("EXPORT")) m.texrepl.flush(m.texture_ram(), m.palette_rgb());
	if (getenv("EXPORT")) fprintf(stderr, "exported %d textures%c", m.texrepl.dumped(), 10);
	if (const char *tr = getenv("TEXRAW")) { FILE *tf = fopen(tr, "wb"); fwrite(m.texture_ram(), 1, 0x400000, tf); fclose(tf); }
	if (const char *td = getenv("TEXDUMP"))
	{   // TEXDUMP=firstpage  -> 8x8 grid of 256x256 pages as grayscale
		int first = atoi(td); int W = 2048, H = 2048; std::vector<uint8_t> g(size_t(W) * H);
		for (int pg = 0; pg < 64; pg++)
			for (int y = 0; y < 256; y++)
				for (int x = 0; x < 256; x++)
					g[size_t((pg / 8) * 256 + y) * W + (pg % 8) * 256 + x] = m.texture_ram()[size_t(first + pg) * 65536 + y * 256 + x];
		size_t l = 0; void *pn = tdefl_write_image_to_png_file_in_memory(g.data(), W, H, 1, &l);
		FILE *fp = fopen("texdump.png", "wb"); fwrite(pn, 1, l, fp); fclose(fp);
	}
	if (!wav.empty() && !pcm.empty())
	{
		FILE *wf = fopen(wav.c_str(), "wb");
		const uint16_t ch = 1;
		uint32_t sr = uint32_t(rate + 0.5), dl = uint32_t(pcm.size() * 2), br = sr * 2 * ch, rl = 36 + dl;
		uint16_t fmt = 1, ba = uint16_t(2 * ch), bps = 16; uint32_t fl = 16;
		fwrite("RIFF", 1, 4, wf); fwrite(&rl, 4, 1, wf); fwrite("WAVEfmt ", 1, 8, wf); fwrite(&fl, 4, 1, wf);
		fwrite(&fmt, 2, 1, wf); fwrite(&ch, 2, 1, wf); fwrite(&sr, 4, 1, wf); fwrite(&br, 4, 1, wf);
		fwrite(&ba, 2, 1, wf); fwrite(&bps, 2, 1, wf); fwrite("data", 1, 4, wf); fwrite(&dl, 4, 1, wf);
		fwrite(pcm.data(), 2, pcm.size(), wf); fclose(wf);
		int peak = 0; for (auto v : pcm) peak = std::max(peak, std::abs(int(v)));
		fprintf(stderr, "audio: %zu samples @ %.1f Hz, %d blocks, peak %d\n", pcm.size(), rate, blocks, peak);
	}
	else fprintf(stderr, "audio: none (%zu samples)\n", pcm.size());
	{   // a checksum of everything the sound board put out (to compare runs)
		uint64_t hsum = 1469598103934665603ull;
		for (int16_t v : pcm) { hsum ^= uint16_t(v); hsum *= 1099511628211ull; }
		fprintf(stderr, "audio checksum %016llX over %zu samples%c", (unsigned long long)hsum, pcm.size(), 10);
	}
	if (m.dcs()) fprintf(stderr, "dcs: writes %llu overwrites(lost) %llu reads %llu\n", (unsigned long long)m.dcs()->stat_writes, (unsigned long long)m.dcs()->stat_overwrites, (unsigned long long)m.dcs()->stat_reads);
	if (!savenv.empty() && !m.save_nvram(savenv)) { fprintf(stderr, "cannot save NVRAM: %s\n", savenv.c_str()); return 1; }
	m.frame_sync();
	int w = m.screen_w(), h = m.screen_h();
	std::vector<uint8_t> rgb(size_t(w) * h * 3);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
		{
			uint32_t c = m.frame_rgba()[y * MidVUnit::FRAME_STRIDE + x];
			uint8_t *d = &rgb[(size_t(y) * w + x) * 3];
			d[0] = c >> 16; d[1] = c >> 8; d[2] = c;
		}
	size_t len = 0;
	void *png = tdefl_write_image_to_png_file_in_memory(rgb.data(), w, h, 3, &len);
	FILE *fp = fopen(shot.c_str(), "wb"); fwrite(png, 1, len, fp); fclose(fp);
	fprintf(stderr, "wrote %s (%dx%d)\n", shot.c_str(), w, h);
	if (m.native_rate_census)
		for (const auto &site : m.native_rate_sites)
		{
			uint32_t off = 0;
			const char *name = m.usa_label_at(site.first, off);
			fprintf(stderr, "NRSITE %05X %s+%X runs %llu%s\n", site.first, name ? name : "?", off, (unsigned long long)site.second,
			        std::binary_search(m.native_rate_fast.begin(), m.native_rate_fast.end(), site.first) ? " fast" : "");
		}
	return 0;
}
