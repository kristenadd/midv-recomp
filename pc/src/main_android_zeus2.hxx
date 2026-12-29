// Cruis'n Exotica in the Android game program (included by main_android.cpp, in its namespace: the window, the sound, the
// controls and the launch's options are those of the V-Unit games). The cores on the cabinet (MidZeus2::threads):
//   core 1  the main CPU (this thread)          core 2  the Zeus 2: its models and polygons, and the GPU's commands
//   core 3  the sound CPU                       core 0  the system, the sound output
// The picture is drawn by the GPU (video/zeus2_gles.h) on the Zeus 2's thread, which owns the EGL context.
struct ExoticaScreen
{
	Zeus2Gles gl;
	std::atomic<uint64_t> polygons{0};   // (drawn so far, for the main thread)
	std::atomic<uint32_t> shown{0}, slow_swaps{0};
	std::atomic<uint32_t> gl_us{0}, swap_us{0};
	std::atomic<uint32_t> last_us[3] = {};   // (timelog: the last picture's wait for the GPU, commands, swap)
	std::atomic<float> powered{0.0f};    // (how far the power-up is, 0..1)

	// the end of a picture, on the drawing's thread
	void picture(MidZeus2 &m)
	{
		// (the board's own rasteriser, off: a read of the frame buffer switches it on - the power-up's memory test does, and
		//  every picture was drawn twice from then on, 100 ms a frame)
		m.zeus_device().m_draw_pixels = false;
		if (m_dpy == EGL_NO_DISPLAY && !start()) return;
		if (g_window_changed.exchange(false)) window();
		const double t0 = os::seconds();
		const double fence0 = gl.fence_waited;
		gl.frame_end(m.zeus_device(), m.frame_rgb(), MidZeus2::FRAME_STRIDE, m.screen_w(), m.screen_h());
		polygons.store(gl.stats.polygons);
		if (g_powering_up.load()) { if (m_surf != EGL_NO_SURFACE && gl.stats.pictures % 10 == 1) progress(); else glFlush(); return; }
		if (m_surf == EGL_NO_SURFACE || g_norender.load()) { glFlush(); return; }
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		int vw = m_w, vh = m_w * 3 / 4;
		if (vh > m_h) { vh = m_h; vw = m_h * 4 / 3; }
		if (vw != m_w || vh != m_h) { glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); }
		else { const GLenum all = GL_COLOR; glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &all); }   // (all of it is drawn over)
		gl.present((m_w - vw) / 2, (m_h - vh) / 2, vw, vh);
		const double t1 = os::seconds();
		eglSwapBuffers(m_dpy, m_surf);
		const double t2 = os::seconds();
		gl_us.fetch_add(uint32_t((t1 - t0) * 1e6));
		swap_us.fetch_add(uint32_t((t2 - t1) * 1e6));
		if (t2 - t1 > 0.012) slow_swaps.fetch_add(1);
		last_us[0].store(uint32_t((gl.fence_waited - fence0) * 1e6));
		last_us[1].store(uint32_t((t1 - t0) * 1e6));
		last_us[2].store(uint32_t((t2 - t1) * 1e6));
		shown.fetch_add(1);
	}

private:
	EGLDisplay m_dpy = EGL_NO_DISPLAY;
	EGLConfig m_cfg = nullptr;
	EGLContext m_ctx = EGL_NO_CONTEXT;
	EGLSurface m_surf = EGL_NO_SURFACE, m_none = EGL_NO_SURFACE;
	EGLint m_format = 0;
	int m_w = 0, m_h = 0;

	// the power-up takes most of a minute on this cabinet: a bar that fills, in place of a black screen
	void progress()
	{
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glDisable(GL_SCISSOR_TEST);
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		glEnable(GL_SCISSOR_TEST);
		const int w = m_w / 2, h = std::max(m_h / 60, 4), x = (m_w - w) / 2, y = m_h / 2;
		glScissor(x, y, w, h);
		glClearColor(0.15f, 0.15f, 0.15f, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		glScissor(x, y, int(float(w) * std::clamp(powered.load(), 0.0f, 1.0f)), h);
		glClearColor(0.95f, 0.65f, 0.1f, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		glDisable(GL_SCISSOR_TEST);
		eglSwapBuffers(m_dpy, m_surf);
	}
	bool start()
	{
		m_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
		eglInitialize(m_dpy, nullptr, nullptr);
		m_cfg = pick_config(m_dpy, g_buf565, m_format);
		const EGLint ctx[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, one[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
		m_ctx = eglCreateContext(m_dpy, m_cfg, EGL_NO_CONTEXT, ctx);
		m_none = eglCreatePbufferSurface(m_dpy, m_cfg, one);   // (while there is no window)
		if (!eglMakeCurrent(m_dpy, m_none, m_none, m_ctx)) { LOG("no OpenGL ES context: %x", eglGetError()); return false; }
		return true;
	}
	void window()
	{
		std::lock_guard<std::mutex> g(g_win_mx);
		eglMakeCurrent(m_dpy, m_none, m_none, m_ctx);
		if (m_surf != EGL_NO_SURFACE) { eglDestroySurface(m_dpy, m_surf); m_surf = EGL_NO_SURFACE; }
		if (!g_window) return;
		if (g_hwscale.load()) ANativeWindow_setBuffersGeometry(g_window, kBufW, kBufH, m_format);
		m_surf = eglCreateWindowSurface(m_dpy, m_cfg, g_window, nullptr);
		if (m_surf == EGL_NO_SURFACE || !eglMakeCurrent(m_dpy, m_surf, m_surf, m_ctx)) { LOG("no window surface: %x", eglGetError()); m_surf = EGL_NO_SURFACE; return; }
		eglSwapInterval(m_dpy, 1);
		eglQuerySurface(m_dpy, m_surf, EGL_WIDTH, &m_w);
		eglQuerySurface(m_dpy, m_surf, EGL_HEIGHT, &m_h);
		LOG("display %dx%d, the window's buffer %s", m_w, m_h, g_buf565 ? "RGB565" : "32-bit");
	}
};

// the inputs: the V-Unit's, as the cabinet's controls give them, at the Zeus 2 board's places
void exotica_inputs(ZeusInputs &z, const MachineInputs &v)
{
	z = ZeusInputs{};
	z.dips = 0xfbff;   // (settings.h dsw_exotica)
	auto on = [&](uint16_t port, uint16_t bit) { return !(port & bit); };
	if (on(v.in0, in0bit::COIN1)) z.system &= uint16_t(~0x0001);
	if (on(v.in0, in0bit::START)) z.system &= uint16_t(~0x0004);
	if (on(v.in0, in0bit::TEST)) z.system &= uint16_t(~0x0010);
	if (on(v.in1, in1bit::VIEW1)) z.in1 &= uint16_t(~0x0010);
	if (on(v.in1, in1bit::VIEW2)) z.in1 &= uint16_t(~0x0020);
	if (on(v.in1, in1bit::VIEW3)) z.in1 &= uint16_t(~0x0040);
	z.gear = v.gear;
	z.wheel = v.wheel;
	z.gas = v.accel;
	z.brake = v.brake;
}

// a new cabinet's calibration, when there is no save (main_zeus2_win.cpp, kFirstCalibration): TEST, the wheel centred, left,
// right, the gas and the brake at their ends
void exotica_calibrate(MidZeus2 &m)
{
	struct Step { int frame, what, value; };   // what: 0 TEST held, 1 the brake, 2 the gas, 3 the wheel
	static const Step cal[] = {
		{1000, 0, 1}, {1010, 0, 0}, {1050, 3, 16}, {1100, 0, 1}, {1110, 0, 0}, {1150, 3, 240}, {1200, 0, 1}, {1210, 0, 0},
		{1250, 3, 128}, {1250, 2, 255}, {1300, 0, 1}, {1310, 0, 0}, {1350, 2, 0}, {1350, 1, 255}, {1400, 0, 1}, {1410, 0, 0}, {1450, 1, 0}};
	int now[4] = {0, 0, 0, 128};
	for (int f = 1; f <= 2400 && !g_quit.load(); f++)
	{
		m.run_frame();
		for (const Step &s : cal) if (s.frame == f) now[s.what] = s.value;
		exotica_inputs(m.inputs, MachineInputs{});
		if (now[0]) m.inputs.system &= uint16_t(~0x0010);
		m.inputs.gear = 0;
		m.inputs.wheel = uint8_t(now[3]); m.inputs.gas = uint8_t(now[2]); m.inputs.brake = uint8_t(now[1]);
		if (f % 30 == 0) read_events(false);
	}
	m.frame_sync();
}

void run_exotica(const std::string &data, const std::string &rom, int core_zeus, int core_dcs)
{
	const std::string version = "exotica-2.4", nv = data + "/" + version;
	std::string err;
	auto screen = std::make_unique<ExoticaScreen>();
	auto m = std::make_unique<MidZeus2>();
	auto fail = [&](const char *what) { LOG("%s: %s", what, err.c_str()); g_quit.store(true); };
	m->threads = true;
	m->zeus_core = core_zeus;
	m->dcs_core = core_dcs;
	exotica_inputs(m->inputs, MachineInputs{});
	std::string from;
	const double t_load = os::seconds();
	const bool loaded = load_card_module(rom, "libmidv_exotica.so", err, from);
	if (loaded) LOG("recompiled program %s: %.2f s", from.c_str(), os::seconds() - t_load);
	if (!loaded) fail("recompiled program");
	else if (!m->load_roms(rom, version, err)) fail("ROM");

	int free_play = -1, difficulty = -1, attract_sound = -1, volume = -1;
	bool new_save = false;
	LaunchSettings wheel;
	auto settings = [&]() {
		wheel.apply_shake();
		auto give = [&](const char *name, int &last, int n, int max) {
			const int v = LaunchSettings::number(name, max);
			if (v < 0 || v == last) return;
			last = v;
			m->set_adjustment(n, uint32_t(v));
			LOG("%s: %d", name, v);
		};
		// (launcher.cpp, exotica_adjustments)
		give("free_play", free_play, 0x1c, 1);
		give("difficulty", difficulty, 0x1e, 9);
		give("attract_sound", attract_sound, 0x21, 1);
		// (the game's own volume, percent of its 0-30; the factory's is 21)
		int v = LaunchSettings::number("volume", 100);
		if (v < 0 && new_save) v = LaunchSettings::VOLUME;
		if (v >= 0 && v != volume)
		{
			volume = v;
			const uint32_t level = uint32_t(v * 30 + 50) / 100;
			m->set_adjustment(9, level);
			LOG("volume: %d (%u of 30)", v, level);
		}
	};
	if (!g_quit.load())
	{
		for (auto *c : {&m->cpu_debug().jit_enabled, &m->cpu_debug().recomp_enabled, &m->cpu_debug().jit_static, &m->cpu_debug().jit_strict}) *c = true;
		auto &d = m->dcs()->cpu_debug();
		d.jit_enabled = d.recomp_enabled = d.jit_static = d.jit_strict = true;
		m->set_display(1, 0);
		screen->gl.set_scale(std::clamp(LaunchSettings::number("scale", 4), 1, 4));
		m->set_gpu(&screen->gl);
		m->on_picture = [&]() { screen->picture(*m); };
		if (!m->load_nvram(nv))
		{
			// the first start: the save that came with the app (build.sh: a calibrated board), or a calibration here
			new_save = true;
			make_dirs(nv);
			for (const char *f : {"nvram", "m48t35", "ioasic"}) copy_asset((std::string("nv/") + f).c_str(), nv + "/" + f);
			if (!m->load_nvram(nv))
			{
				LOG("no save: calibrating the controls");
				m->reset();
				exotica_calibrate(*m);
				m->save_nvram(nv);
				m->load_nvram(nv);
			}
		}
		g_resumed.store(false);
		settings();
		m->skip_chip_tests = true;   // (not before: the calibration above goes by the whole power-up)
		m->reset();
		// the power-up at full speed, no sound, no picture, until the attract mode draws
		const double t0 = os::seconds();
		int f = 0, drawn = 0;
		uint64_t polys = 0;
		for (; f < 6000 && !g_quit.load(); f++)
		{
			exotica_inputs(m->inputs, MachineInputs{});
			m->run_frame();
			const uint64_t now = screen->polygons.load();
			drawn = now - polys > 100 ? drawn + 1 : 0;
			polys = now;
			screen->powered.store(float(f) / 980.0f);   // (version 2.4, a calibrated board, without the chip tests)
			if (f > 300 && drawn >= 3) break;
			if (f % 30 == 0) read_events(false);
		}
		LOG("power-up: %d frames in %.1f s", f, os::seconds() - t0);
		m->frame_sync();
		g_powering_up.store(false);
		m->on_audio = [](const int16_t *b, int n, double r) { g_sound.push(b, n, r); };
		g_sound.channels = 2;
		g_sound.open();
	}

	// The emulation, held to the sound (main_android.cpp's loop: the panel's 63.65 Hz shows the board's 57.13 pictures)
	Controls controls;
	WheelShake wheel_shake;
	ZeusTelemetry telemetry;
	const bool autoplay = intent_option("autoplay") == "1";
	ExoticaPilot pilot;
	pilot.menu_wheel = uint8_t(std::max(LaunchSettings::number("menuwheel", 255), 0) ? LaunchSettings::number("menuwheel", 255) : 128);
	uint64_t frames = 0, slow = 0;
	double queue_s = 0.08;
	if (const int qm = std::atoi(intent_option("queue").c_str()); qm >= 20 && qm <= 500) queue_s = qm / 1000.0;
	double stat_t = os::seconds(), stat_emu = 0.0, stat_worst = 0.0, stat_zeus = m ? m->zeus().split_waited() : 0.0, stat_dcs = m ? m->dcs_waited() : 0.0;
	// (testing) --es timelog <file>: every frame's times: frame, race, ms, ms of these waited for the
	// Zeus and for the sound board, ms of sound queued before it, ms since the frame before it began, thousand CPU cycles,
	// and of the picture before: microseconds waited for the GPU, of all its GPU commands (that wait included), of the swap
	std::unique_ptr<FILE, int (*)(FILE *)> tl(intent_option("timelog").empty() ? nullptr : std::fopen(intent_option("timelog").c_str(), "w"), std::fclose);
	double tl_last = 0.0;
	uint64_t tl_frame = 0;
	while (!g_quit.load())
	{
		read_events(g_paused.load());
		if (g_paused.load()) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
		if (g_resumed.exchange(false)) settings();
		const double q = g_sound.queued_seconds();
		if (q >= queue_s) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
		MachineInputs in;
		controls.apply(in, 0);
		exotica_inputs(m->inputs, in);
		if (autoplay) pilot.step(*m);
		const double t0 = os::seconds(), z0 = m->zeus().split_waited(), d0 = m->dcs_waited();
		const uint64_t c0 = m->wait_cycles_skipped + m->sort_cycles_skipped;
		m->run_frame();
		const double dt = os::seconds() - t0;
		if (wheel.shaking) { Telemetry t; const bool race = telemetry.read(*m, t); g_wheel.set(wheel_shake.tick(wheel.shake, race, t, int8_t(m->outputs.wheel_motor))); }
		if (tl)
		{
			std::fprintf(tl.get(), "%llu %u %.2f %.2f %.2f %.0f %.2f %.0f %u %u %u\n", (unsigned long long)++tl_frame, unsigned(m->peek(0x78)), dt * 1e3, (m->zeus().split_waited() - z0) * 1e3,
			             (m->dcs_waited() - d0) * 1e3, q * 1e3, (t0 - tl_last) * 1e3, (30e6 / m->refresh_hz() - double(m->wait_cycles_skipped + m->sort_cycles_skipped - c0)) / 1e3,
			             unsigned(screen->last_us[0].load()), unsigned(screen->last_us[1].load()), unsigned(screen->last_us[2].load()));
			if (tl_frame % 60 == 0) std::fflush(tl.get());
			tl_last = t0;
		}
		stat_emu += dt; stat_worst = std::max(stat_worst, dt);
		frames++;
		if (dt > 1.0 / m->refresh_hz()) slow++;
		if (m->cpu_debug().recomp_stopped) { LOG("the recompiled program has no block for main CPU address %06X: stopped", m->cpu_debug().recomp_stop_pc); break; }
		if (m->dcs()->cpu_debug().recomp_stopped) { LOG("the recompiled program has no block for sound CPU address %04X: stopped", m->dcs()->cpu_debug().recomp_stop_pc); break; }
		if (const double now = os::seconds(); now - stat_t >= 10.0)
		{
			const uint32_t shown = screen->shown.exchange(0);
			LOG("%.2f frames a second (race %u): emulation %.2f ms a frame on average (Zeus wait %.2f, sound wait %.2f), slowest %.2f ms, %llu over the frame's time; sound queued %.0f ms, %u ms without sound; "
			    "%u pictures shown, GPU commands %.2f ms, swap %.2f ms, %u slow swaps", double(frames) / (now - stat_t), unsigned(m->peek(0x78)),
			    stat_emu * 1000.0 / double(std::max<uint64_t>(frames, 1)), (m->zeus().split_waited() - stat_zeus) * 1000.0 / double(std::max<uint64_t>(frames, 1)),
			    (m->dcs_waited() - stat_dcs) * 1000.0 / double(std::max<uint64_t>(frames, 1)), stat_worst * 1000.0, (unsigned long long)slow, q * 1000.0,
			    unsigned(uint64_t(g_sound.starved.exchange(0)) * 1000 / uint64_t(g_sound.out_rate)), shown,
			    screen->gl_us.exchange(0) / 1000.0 / std::max(shown, 1u), screen->swap_us.exchange(0) / 1000.0 / std::max(shown, 1u), screen->slow_swaps.exchange(0));
			stat_zeus = m->zeus().split_waited(); stat_dcs = m->dcs_waited();
			frames = slow = 0; stat_emu = stat_worst = 0.0; stat_t = now;
		}
	}
	g_quit.store(true);
	g_sound.close();
	if (m)
	{
		m->frame_sync();
		if (!g_powering_up.load()) m->save_nvram(nv);
	}
}
