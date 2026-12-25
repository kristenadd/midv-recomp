// Midway V-Unit (Cruis'n USA) machine -- see midvunit.h
#include "midvunit.h"
#include "rom_crcs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <cstdlib>

#include "../../third_party/miniz/miniz.h"
#include "default_nvram.h"
#include "default_world_nvram.h"
#include "default_offroad_nvram.h"
#include "cmos.h"
#include "telemetry.h"
#include "../perf.h"
#include "raster_worker.h"

#include "../platform/os.h"
namespace {
struct PerfTimer
{
	double &acc;
	uint64_t t0;
	explicit PerfTimer(double &a) : acc(a), t0(os::ticks()) {}
	~PerfTimer() { acc += double(os::ticks() - t0) * 1000.0 / double(os::tick_rate()); }
};
}
namespace {

constexpr uint64_t CPU_HZ = 25000000;          // 50 MHz / 2 clocks per instruction cycle
constexpr double   VIDEO_PIXCLK = 33333333.0 / 2.0;

inline uint8_t pal5(uint32_t v) { v &= 31; return uint8_t((v << 3) | (v >> 2)); }

// ---- ROM loading -----------------------------------------------------------------------

struct ZipFile
{
	mz_zip_archive z{};
	bool open = false;
	~ZipFile() { if (open) mz_zip_reader_end(&z); }

	bool init(const std::string &path)
	{
		if (!mz_zip_reader_init_file(&z, path.c_str(), 0))
			return false;
		open = true;
		return true;
	}

	// find an entry: prefix must match exactly (directory), name must end with 'suffix'
	int find(const std::string &dir, const std::string &suffix) const
	{
		int n = int(mz_zip_reader_get_num_files(const_cast<mz_zip_archive *>(&z)));
		for (int i = 0; i < n; i++)
		{
			char name[512];
			mz_zip_reader_get_filename(const_cast<mz_zip_archive *>(&z), i, name, sizeof(name));
			std::string s(name);
			std::string d;
			auto slash = s.rfind('/');
			if (slash != std::string::npos)
				d = s.substr(0, slash + 1);
			if (d != dir)
				continue;
			if (s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0)
				return i;
		}
		return -1;
	}

	bool extract(int idx, std::vector<uint8_t> &out)
	{
		mz_zip_archive_file_stat st;
		if (!mz_zip_reader_file_stat(&z, idx, &st))
			return false;
		out.resize(size_t(st.m_uncomp_size));
		return mz_zip_reader_extract_to_mem(&z, idx, out.data(), out.size(), 0) != 0;
	}
};

// A loaded ROM against rom_crcs.h: `version` is the program version for u10..u13, "usa" / "world" for the shared ROMs.
// Returns false and fills `err` when it is not that ROM; `found` is the version the file belongs to, if any.
bool rom_matches(const std::string &version, int unit, const std::vector<uint8_t> &data, std::string &err)
{
	const uint32_t crc = uint32_t(mz_crc32(MZ_CRC32_INIT, data.data(), data.size()));
	const char *other = nullptr;
	bool known = false;
	for (const RomCrc &r : kRomCrcs)
	{
		if (r.unit != unit) continue;
		if (version == r.version) { known = true; if (r.crc == crc && r.size == data.size()) return true; }
		else if (r.crc == crc && r.size == data.size()) other = r.version;
	}
	if (!known) return true;   // (no entry for this version: nothing to check against)
	char b[16];
	std::snprintf(b, sizeof b, "%08X", crc);
	const bool program = unit >= 10 && unit <= 13;
	err = "ROM u" + std::to_string(unit) + " is not the one of " + (program ? "version " + version : "this game") + " (CRC " + b + ")";
	if (other) err += std::string(": it is the ROM of ") + (std::string(other) == "usa" ? "Cruis'n USA" : std::string(other) == "world" ? "Cruis'n World" : std::string(other) == "offroad" ? "Off Road Challenge" : std::string("version ") + other)
	                  + ". Choose that version in the launcher, or load the set that holds " + version + ".";
	else err += ": the file is damaged or not from a known set.";
	return false;
}

const std::map<std::string, std::string> &version_dirs()
{
	static const std::map<std::string, std::string> m = {
		{"4.5", ""}, {"4.4", "crusnusa44/"}, {"4.1", "crusnusa41/"}, {"4.0", "crusnusa40/"},
		{"2.1", "crusnusa21/"}, {"2.0", "crusnusa20/"}, {"1.1", "crusnusa11/"},
		{"world-2.5", ""}, {"world-2.4", "crusnwld24/"}, {"world-2.3", "crusnwld23/"},
		{"world-2.0", "crusnwld20/"}, {"world-1.9", "crusnwld19/"},
		{"world-1.7", "crusnwld17/"}, {"world-1.3", "crusnwld13/"},
		{"offroad-1.63", ""}, {"offroad-1.5", "offroadc5/"}, {"offroad-1.4", "offroadc4/"},
		{"offroad-1.3", "offroadc3/"}, {"offroad-1.1", "offroadc1/"}, {"offroad-1.0", "offroadc0/"},
	};
	return m;
}

} // namespace

// ---------------------------------------------------------------------------------------

MidVUnit::MidVUnit()
{
	m_bus = std::make_unique<tms320c3x_device::bus_t>();
	m_bus->ctx = this;
	m_bus->slow_read = &MidVUnit::read_thunk;
	m_bus->slow_write = &MidVUnit::write_thunk;
	m_bus->slow_write_block = &MidVUnit::write_block_thunk;

	m_ram0.assign(0x20000, 0);
	// RAM1 is 128K words at 0x400000; the 128K words after it (0x420000) are not used by the game. They are mapped as extra RAM
	// for the enlarged object pool of the long draw distance (see setup_idle_hooks).
	m_ram1.assign(0x40000, 0);
	m_rom.assign(0x400000, 0);
	m_nvram.assign(0x2000, 0xffffffffu);   // NVRAM default: all ones
	m_paletteram.assign(0x8000, 0);
	m_palette_rgb.assign(0x8000, 0);
	m_pal_gen++;
	m_videoram.assign(0x80000, 0);
	m_textureram.assign(0x400000, 0);
	m_frame.assign(FRAME_STRIDE * 512, 0);
	sound_rom.assign(0x1000000, 0xff);
	m_cpu_layer.assign(0x80000, 0);

	// fast paths: RAM at 0x000000 and 0x400000, ROM at 0xc00000
	for (int p = 0; p < 0x20000 / tms320c3x_device::PAGE_WORDS; p++)
	{
		m_bus->rpage[p] = &m_ram0[p * tms320c3x_device::PAGE_WORDS];
		m_bus->wpage[p] = &m_ram0[p * tms320c3x_device::PAGE_WORDS];
	}
	for (int p = 0; p < int(m_ram1.size()) / tms320c3x_device::PAGE_WORDS; p++)
	{
		int q = (0x400000 >> tms320c3x_device::PAGE_SHIFT) + p;
		m_bus->rpage[q] = &m_ram1[p * tms320c3x_device::PAGE_WORDS];
		m_bus->wpage[q] = &m_ram1[p * tms320c3x_device::PAGE_WORDS];
	}
	// internal RAM (game code runs from it): fast page instead of the slow bus path
	m_bus->rpage[0x809000 >> tms320c3x_device::PAGE_SHIFT] = m_iram_page;
	m_bus->wpage[0x809000 >> tms320c3x_device::PAGE_SHIFT] = m_iram_page;
	for (int p = 0; p < 0x400000 / tms320c3x_device::PAGE_WORDS; p++)
		m_bus->rpage[(0xc00000 >> tms320c3x_device::PAGE_SHIFT) + p] = &m_rom[p * tms320c3x_device::PAGE_WORDS];

	m_cpu = std::make_unique<tms320c3x_device>(m_bus.get(), tms320c3x_device::CHIP_TYPE_TMS320C31, 2);
	m_cpu->on_xf0 = [](int) {};
	m_cpu->on_xf1 = [](int) {};
}

MidVUnit::~MidVUnit()
{
	tween_twin_stop();   // (the twin's thread reads this machine's slots)
	m_raster.reset();
	m_dcs_worker.reset();   // first: its last slices still deliver sound into members declared after it
}

bool MidVUnit::load_roms(const std::string &zip_path, const std::string &version, std::string &err)
{
	m_rom_zip = zip_path;
	ZipFile zf;
	if (!zf.init(zip_path))
	{
		err = "cannot open ROM zip: " + zip_path;
		return false;
	}

	auto vd = version_dirs().find(version);
	if (vd == version_dirs().end())
	{
		err = "unknown version '" + version + "'";
		return false;
	}
	const std::string &dir = vd->second;

	m_code_orig.clear();
	m_world = version.rfind("world-", 0) == 0;
	m_offroad = version.rfind("offroad-", 0) == 0;
	const char *const shared_key = m_world ? "world" : m_offroad ? "offroad" : "usa";   // (rom_crcs.h)
	const bool big_images = m_world || m_offroad;   // three image banks of 4 MB (Cruis'n USA: four of 2 MB)
	m_rom_version = version;
	// The three kinds of MAME sets. Merged: one zip, the parent's files at its root and each clone's four program ROMs in a
	// subdirectory. Non-merged: a zip per version with all of its files at the root. Split: a clone's zip holds only its four
	// program ROMs (at the root) and takes graphics and sound from the parent's zip beside it.
	ZipFile parent;
	ZipFile *shared = &zf;
	if (zf.find("", ".u14") < 0)
	{
		const char *const parent_name = m_world ? "crusnwld.zip" : m_offroad ? "offroadc.zip" : "crusnusa.zip";
		const size_t slash = zip_path.find_last_of("/\\");
		const std::string parent_path = (slash == std::string::npos ? "" : zip_path.substr(0, slash + 1)) + parent_name;
		if (!parent.init(parent_path)) { err = std::string("graphics and sound ROMs missing; put ") + parent_name + " beside the clone zip"; return false; }
		shared = &parent;
	}
	if (m_world || m_offroad) m_adc_shift = 16;
	else m_adc_shift = 24;
	std::fill(m_rom.begin(), m_rom.end(), 0xffffffffu);

	auto load_game = [&](ZipFile &source, const std::string &d, int unit, uint32_t byteoff, int lane) -> bool {
		char suffix[16];
		std::snprintf(suffix, sizeof(suffix), ".u%d", unit);
		int idx = source.find(d, suffix);
		// a clone's own zip (non-merged or split): its program ROMs are at the root; they are checked against the version below
		if (idx < 0 && !d.empty() && !m_world && unit >= 10 && unit <= 13) idx = source.find("", suffix);
		if (idx < 0 && m_world && unit >= 10 && unit <= 13 && &source == &zf)
		{
			const std::string file = version.substr(6) + (version == "world-2.5" ? "_cruisn_world_automatic_u" : "_cruisn_world_u")
				+ std::to_string(unit) + (version == "world-2.5" ? ".u" : "_game.u") + std::to_string(unit);
			idx = source.find("", file);
		}
		if (idx < 0)
		{
			err = "missing ROM u" + std::to_string(unit) + " in '" + d + "'";
			// a program ROM of another version at the zip's root (a split parent set loaded with a clone's version chosen)?
			std::vector<uint8_t> other;
			std::string what;
			const int root = unit >= 10 && unit <= 13 ? source.find("", suffix) : -1;
			if (root >= 0 && source.extract(root, other) && !rom_matches(version, unit, other, what))
				err = "this ROM set does not hold version " + version + ": " + what;
			return false;
		}
		std::vector<uint8_t> data;
		if (!source.extract(idx, data))
		{
			err = "extract failed for u" + std::to_string(unit);
			return false;
		}
		if (!rom_matches(unit >= 10 && unit <= 13 ? version : shared_key, unit, data, err)) return false;
		// ROM_LOAD32_BYTE: file byte i goes to byte 'lane' of 32-bit word (byteoff/4 + i)
		uint8_t *rom8 = reinterpret_cast<uint8_t *>(m_rom.data());
		for (size_t i = 0; i < data.size(); i++)
		{
			size_t o = byteoff + i * 4 + lane;
			if (o < m_rom.size() * 4)
				rom8[o] = data[i];
		}
		return true;
	};

	// u10..u13 : version specific, at 0x000000
	for (int u = 10; u <= 13; u++)
		if (!load_game(zf, dir, u, 0x000000, u - 10))
			return false;
	// World and Off Road Challenge have three 4-MB image banks; USA has four 2-MB banks.
	for (int g = 0; g < (big_images ? 3 : 4); g++)
		for (int l = 0; l < 4; l++)
			if (!load_game(*shared, "", 14 + g * 4 + l, (big_images ? 0x400000 : 0x200000) + g * (big_images ? 0x400000 : 0x200000), l))
				return false;

	// sound ROMs u2..u9 : ROM_LOAD16_BYTE at i * 0x200000 (low byte lane)
	std::fill(sound_rom.begin(), sound_rom.end(), 0xff);
	for (int i = 0; i < 8; i++)
	{
		char suffix[16];
		std::snprintf(suffix, sizeof(suffix), ".u%d", 2 + i);
		int idx = shared->find("", suffix);
		if (idx < 0)
		{
			err = "missing sound ROM u" + std::to_string(2 + i);
			return false;
		}
		std::vector<uint8_t> data;
		if (!shared->extract(idx, data))
		{
			err = "extract failed for sound ROM";
			return false;
		}
		if (!rom_matches(shared_key, 2 + i, data, err)) return false;
		for (size_t k = 0; k < data.size(); k++)
			sound_rom[size_t(i) * 0x200000 + k * 2] = data[k];
	}

	m_dcs = std::make_unique<Dcs1>(reinterpret_cast<const uint16_t *>(sound_rom.data()), sound_rom.size() / 2);
	m_dcs->on_audio = [this](const int16_t *b, int n, double r) {
		if (!m_dcs_worker) { if (on_audio) on_audio(b, n, r); return; }
		std::unique_lock<std::mutex> lk(m_aud_mx, std::defer_lock);
		if (dcs_thread == 3) lk.lock();   // (a frame behind: the main thread takes the sound while the worker makes more)
		m_aud_pcm.insert(m_aud_pcm.end(), b, b + n);   // worker thread (or the main thread while the worker is drained)
		m_aud_ev.push_back({n, r, -1});
	};
	m_dcs->on_audio_enable = [this](bool e) {
		if (!m_dcs_worker) { if (on_audio_enable) on_audio_enable(e); return; }
		std::unique_lock<std::mutex> lk(m_aud_mx, std::defer_lock);
		if (dcs_thread == 3) lk.lock();
		m_aud_ev.push_back({0, 0.0, e ? 1 : 0});
	};
	on_sound_data = [this](uint8_t d) { dcs_write(d); };
	on_dcs_reset = [this](int st) {
		// (the game sets the line every frame: a frame behind it is an event in the worker's order, DcsWorker::run_item)
		if (dcs_pipelined()) { m_dcs_worker->reset_line(st); return; }
		dcs_direct(); m_dcs->reset_w(st);
	};
	return true;
}

// The DIP switches of a linked game (MAME's midvunit.cpp, the three games' SW2):
//   Cruis'n USA:        bit 0 clear = master, set = slave; bit 2 clear = linking on (two cabinets)
//   Cruis'n World:      bits 0-1 the cabinet's number less one; bit 2 clear = linking on; bits 3-4 the number of cabinets
//                       less one
//   Off Road Challenge: bit 5 clear = link on; bits 6-7 the cabinet: 3, 2, 1, 0 for the first to the fourth
uint16_t MidVUnit::link_dsw(uint16_t dsw, int cabinet, int cabinets) const
{
	cabinet = std::clamp(cabinet, 1, 4);
	cabinets = std::clamp(cabinets, 2, 4);
	if (m_offroad) return uint16_t((dsw & ~0x00e0) | (uint16_t(4 - cabinet) << 6));
	if (m_world) return uint16_t((dsw & ~0x001f) | uint16_t(cabinet - 1) | (uint16_t(cabinets - 1) << 3));
	return uint16_t((dsw & ~0x0005) | (cabinet > 1 ? 1 : 0));
}

int MidVUnit::apply_game_patches(std::vector<uint32_t> &rom, const RomPatchOptions &o, std::string &log) const
{
	const int skipped = o.skip_chip_tests ? skip_chip_tests(rom, log) : 0;
	return skipped + (m_world ? apply_world_rom_patches(rom, o, log) : m_offroad ? apply_offroad_rom_patches(rom, o, log) : apply_rom_patches(rom, o, log));
}

std::vector<std::pair<uint32_t, uint32_t>> MidVUnit::patch_sites() const
{
	std::vector<std::pair<uint32_t, uint32_t>> site;
	if (m_code_orig.empty()) return site;
	auto patched = [&](const RomPatchOptions &o) {
		std::vector<uint32_t> r(m_rom.begin(), m_rom.end());
		std::copy(m_code_orig.begin(), m_code_orig.end(), r.begin());
		std::string log;
		apply_game_patches(r, o, log);
		r.resize(0x20000);
		return r;
	};
	const std::vector<uint32_t> base = patched(rom_patches);
	std::vector<RomPatchOptions> variants;
	for (int dd : {25, 50, 75, 90, 110, 125, 150, 200, 250, 300, 400, 500, 600, 800, 1000}) { RomPatchOptions o = rom_patches; o.draw_distance_pct = dd; variants.push_back(o); }
	for (int wm : {0, 32, 64, 96, 128, 160, 192, 224, 256}) { RomPatchOptions o = rom_patches; o.wide_margin = wm; variants.push_back(o); }
	for (int rb : {0, 25, 50, 75, 150, 200, 300}) { RomPatchOptions o = rom_patches; o.rubberband_pct = rb; variants.push_back(o); }
	{ RomPatchOptions o = rom_patches; o.no_lod = !o.no_lod; variants.push_back(o); }
	{ RomPatchOptions o = rom_patches; o.smooth_frames = !o.smooth_frames; variants.push_back(o); }
	{ RomPatchOptions o = rom_patches; o.cruise_leg_rate = !o.cruise_leg_rate; variants.push_back(o); }
	{ RomPatchOptions o = rom_patches; o.world_garage_timeout = !o.world_garage_timeout; variants.push_back(o); }
	{ RomPatchOptions o = rom_patches; o.attract_sound_always = !o.attract_sound_always; variants.push_back(o); }
	for (const RomPatchOptions &o : variants)
	{
		const std::vector<uint32_t> v = patched(o);
		for (size_t i = 0; i < 0x20000; i++)
			if (v[i] != base[i]) { site.emplace_back(uint32_t(i), v[i]); site.emplace_back(uint32_t(i), base[i]); }
	}
	std::sort(site.begin(), site.end());
	site.erase(std::unique(site.begin(), site.end()), site.end());
	return site;
}

void MidVUnit::set_live_wide_margin(int margin)
{
	margin = std::max(0, margin);
	m_wide = margin;
	if (margin == rom_patches.wide_margin || m_code_orig.empty()) return;
	RomPatchOptions o = rom_patches;
	o.wide_margin = margin;
	// the program patched as reset() did and as it would with the new margin: only the words these two differ in change
	// (what the game or a hook keeps in the ROM image otherwise, e.g. Cruis'n World's longer distance table, stays)
	auto patched = [&](const RomPatchOptions &with) {
		std::vector<uint32_t> r(m_rom.begin(), m_rom.end());
		std::copy(m_code_orig.begin(), m_code_orig.end(), r.begin());
		std::string log;
		apply_game_patches(r, with, log);
		return r;
	};
	const std::vector<uint32_t> before = patched(rom_patches), r = patched(o);
	int changed = 0;
	for (size_t i = 0; i < r.size() && i < m_rom.size(); i++)
	{
		if (r[i] == before[i] || m_rom[i] != before[i]) continue;
		const uint32_t was = m_rom[i];
		m_rom[i] = r[i];
		// the RAM copy (boot: the first 128K words), unless the game has written that word since
		if (i < 0x20000 && i < m_ram0.size() && m_ram0[i] == was) m_cpu->poke_code(uint32_t(i), r[i]);
		changed++;
	}
	rom_patches.wide_margin = margin;
	if (std::getenv("ROMPATCH_LOG")) std::fprintf(stderr, "live margin %d: %d words%c", margin, changed, 10);
}

std::vector<std::vector<uint32_t>> MidVUnit::patch_images() const
{
	std::vector<std::vector<uint32_t>> images;
	if (m_code_orig.empty()) return images;
	auto add = [&](const RomPatchOptions &o) {
		std::vector<uint32_t> r(m_rom.begin(), m_rom.end());
		std::copy(m_code_orig.begin(), m_code_orig.end(), r.begin());
		std::string log;
		apply_game_patches(r, o, log);
		r.resize(0x20000);
		if (std::find(images.begin(), images.end(), r) == images.end()) images.push_back(std::move(r));
	};
	add(rom_patches);
	for (int dd : {rom_patches.draw_distance_pct, 100, 50, 400})
		for (int lod = 0; lod < 2; lod++)
			for (int wm : {rom_patches.wide_margin, 0, 128})
			{
				RomPatchOptions o = rom_patches;
				o.draw_distance_pct = dd; o.no_lod = lod != 0; o.wide_margin = wm;
				add(o);
				{ RomPatchOptions t = o; t.smooth_frames = !t.smooth_frames; add(t); }
				{ RomPatchOptions t = o; t.cruise_leg_rate = !t.cruise_leg_rate; add(t); }
				{ RomPatchOptions t = o; t.world_garage_timeout = !t.world_garage_timeout; add(t); }
				{ RomPatchOptions t = o; t.attract_sound_always = !t.attract_sound_always; add(t); }
				{ RomPatchOptions t = o; t.rubberband_pct = t.rubberband_pct == 100 ? 150 : 100; add(t); }
				{ RomPatchOptions t = o; t.depth_points = !t.depth_points; add(t); }
			}
	// every draw distance the launcher offers, and the one a game program sets for it with the distance fade on: its
	// numbers stand in tables inside the code (recomp_write makes the blocks around them), and a module has to hold for
	// each of them, not only for the four above
	for (int step : {25, 50, 75, 100, 150, 200, 300, 400, 500, 600})
		for (int dd : {step, faded_draw_distance(step)})
			for (int lod = 0; lod < 2; lod++) { RomPatchOptions o = rom_patches; o.draw_distance_pct = dd; o.no_lod = lod != 0; add(o); }
	return images;
}

void MidVUnit::reset()
{
	raster_sync();
	if (m_twin) tween_free_slot(-1);   // (the twin's thread reads the slots this resets)
	if (m_world && m_world_dd_table_words && m_world_dd_table_start + m_world_dd_table_words <= m_rom.size())
	{
		std::fill(m_rom.begin() + m_world_dd_table_start,
		          m_rom.begin() + m_world_dd_table_start + m_world_dd_table_words, 0xffffffffu);
		m_world_dd_table_start = m_world_dd_table_words = 0;
	}
	// Optional program patches go into the in-memory ROM image (the game re-copies its code from the ROM while it runs,
	// so patching only the RAM copy would be undone). The image is restored from the pristine copy first.
	if (m_code_orig.empty()) m_code_orig.assign(m_rom.begin(), m_rom.begin() + 0x20000);
	std::copy(m_code_orig.begin(), m_code_orig.end(), m_rom.begin());
	m_cpu->recomp_pristine = m_code_orig.data();   // (the static program's check of its module: which words a patch wrote)
	// the link to other cabinets: the game's kind of protocol, the CPU's interrupt 2 and the DIP switches
	link.cpu_pc = [this]() { return m_cpu->pc(); };
	link.cpu_irq = [this](int line, int state) { m_cpu->set_input(line, state); };
	link.dsw_read = [this]() { return uint32_t(inputs.dsw); };
	link.set_linktype(m_offroad ? 3 : m_world ? 2 : 1);
	link.reset();
	{
		std::string plog;
		if (m_offroad)
		{
			// (the longer 1/z table, from the unpatched ROM; its pages are mapped for reading only, and unmapped again
			// when the setting no longer needs it)
			for (size_t p = 0; p < m_or_ztable.size() / tms320c3x_device::PAGE_WORDS; p++) m_bus->rpage[(kOffroadZTable >> tms320c3x_device::PAGE_SHIFT) + p] = nullptr;
			offroad_z_table(m_rom, rom_patches.draw_distance_pct, m_or_ztable);
			for (size_t p = 0; p < m_or_ztable.size() / tms320c3x_device::PAGE_WORDS; p++)
				m_bus->rpage[(kOffroadZTable >> tms320c3x_device::PAGE_SHIFT) + p] = &m_or_ztable[p * tms320c3x_device::PAGE_WORDS];
		}
		int n = apply_game_patches(m_rom, rom_patches, plog);
		if (m_world && rom_patches.draw_distance_pct > 100 && m_rom.size() > 0x4d)
		{
			const uint32_t ptr = m_rom[0x4d];
			if (ptr >= 0xC20050u && ptr < 0xC00000u + m_rom.size())
			{
				m_world_dd_table_start = size_t(ptr - 0xC00000u - 80u);
				m_world_dd_table_words = 80u + size_t(4999 * double(rom_patches.draw_distance_pct) / 100.0) + 2u;
			}
		}
		if (std::getenv("ROMPATCH_LOG")) std::fprintf(stderr, "ROM patches: %d\n%s", n, plog.c_str());
	}
	// boot: the first 128K words of the ROM are copied to RAM at 0
	std::copy(m_rom.begin(), m_rom.begin() + 0x20000, m_ram0.begin());
	m_sync_ready = false;
	if (m_world) { setup_world_feedback_hooks(); world_zone_setup(); }
	else if (m_offroad) setup_offroad_hooks();
	else setup_idle_hooks();
	// the hand-written routines the program has, on hooks of their own
	m_cpu->native_enabled = native_routines;
	native_routines_found = m_cpu->native_install();
	m_cpu->refresh_hooks();

	m_control_data = 0;
	m_world_bit_index = 0;
	m_pic_latch = 0;
	m_pic_state = m_pic_index = m_pic_total = m_pic_addr = m_pic_time_index = 0;
	m_pic_time_written = false;
	std::fill(std::begin(m_pic_nvram), std::end(m_pic_nvram), 0xff);
	if (m_world || m_offroad)
	{
		// MAME's Midway PIC2 serial encoding (fixed, reproducible cabinet identity). The first three digits are the game's
		// number, which the program checks: 450 Cruis'n World, 230 Off Road Challenge (MAME's set_upper).
		const uint32_t serial = m_offroad ? 230123456 : 450123456;
		uint8_t digit[9];
		for (int i = 0; i < 9; i++) { uint32_t div = 1; for (int j = i + 1; j < 9; j++) div *= 10; digit[i] = uint8_t((serial / div) % 10); }
		m_pic_data[12] = 0x12; m_pic_data[13] = 0x34;
		const uint32_t date = 0x174 * (1996 - 1980) + 0x1f * 11 + 11;
		m_pic_data[10] = uint8_t(date >> 8); m_pic_data[11] = uint8_t(date);
		uint32_t v = (digit[4] + digit[7] * 10 + digit[1] * 100 + 5 * m_pic_data[13]) * 0x1bcd + 0x1f3f0;
		for (int i = 0; i < 3; i++) m_pic_data[7 + i] = uint8_t(v >> (i * 8));
		v = (digit[6] + digit[8] * 10 + digit[0] * 100 + digit[2] * 10000 + 2 * m_pic_data[13] + m_pic_data[12]) * 0x107f + 0x71e259;
		for (int i = 0; i < 4; i++) m_pic_data[3 + i] = uint8_t(v >> (i * 8));
		v = (digit[5] * 10 + digit[3] * 100 + m_pic_data[12]) * 0x245 + 0x3d74;
		for (int i = 0; i < 3; i++) m_pic_data[i] = uint8_t(v >> (i * 8));
	}
	m_cmos_protected = 0;
	m_page_control = 0;
	m_dma_data_index = 0;
	std::memset(m_video_regs, 0, sizeof(m_video_regs));
	m_irq_line = -1;
	m_cycles_total = 0;
	m_cycle_frac = 0;
	m_adc_event = ~0ull;
	m_adc_intr = false;
	m_timer_start[0] = m_timer_start[1] = 0;
	m_timer_rate = 10000000.0;
	m_htotal = 666; m_vtotal = 432; m_vis_w = 512; m_vis_h = 400;
	m_refresh_hz = VIDEO_PIXCLK / (m_htotal * m_vtotal);
	m_cpu->reset();
	if (m_dcs)
	{
		dcs_direct();
		m_dcs->reset_w(0);
		m_dcs->reset_w(1);
		const bool want = dcs_thread > 0 || (dcs_thread < 0 && DcsWorker::worthwhile());
		if (want && !m_dcs_worker) { m_dcs_worker = std::make_unique<DcsWorker>(*m_dcs, dcs_core); m_dcs_worker->steal_awake = dcs_thread != 2; }
		if (!want && m_dcs_worker) { dcs_end_frame(); m_dcs_worker.reset(); }
	}
	m_wheel_board_output = 0;
	m_wheel_board_last = 0;
	galil_set_input(":");
	// (tween: the twin is a machine with these settings - set up anew with them)
	if (m_twin) tween_twin_config();
}

// The emulated CPU's clock factor for the coming frame.
//
// A longer draw distance keeps several times more scenery alive, and the arcade CPU then needs three or four vblanks per game
// frame instead of two. The game counts its sequences (ready - set - go, the flag girl, logos, everything that SLEEPs) in game
// frames, so they would run at half speed, and the picture would stutter. The game itself limits the frame rate with its governor
// (FRAMRATE: at least FRAMRATE + 1 vblanks per frame, 1 in races and in the attract drive), so giving the CPU more clock there
// only lets it keep the governor's pace again: measured with 400 % and 21:9, three times the clock gives exactly the original
// cadence in races (2 vblanks), at the end of a race and in the attract drive (3 vblanks).
// Where the game sets no governor (the first selection screen, logos) the original pace is given by the CPU alone; there the
// clock is raised only moderately, in proportion to the draw distance, and not at all while no scenery is loaded.
void MidVUnit::update_clock()
{
	int q = std::max(1, cpu_overclock) * 4;
	const int dd = rom_patches.draw_distance_pct;
	if (auto_overclock && dd > 100 && m_dgroup_count_addr)
	{
		const uint32_t groups = m_ram0[m_dgroup_count_addr];
		if (groups > 0 && groups <= 20)
		{
			const bool governed = m_framrate_addr && m_ram0[m_framrate_addr] >= 1 && m_ram0[m_framrate_addr] <= 4;
			// (mode 2 of catch_up did all the extra work itself and kept the clock at 1)
			const int want = governed ? (steady_cadence == 2 ? 4 : (dd >= 500 ? 16 : dd >= 300 ? 12 : 8)) : 4 + (dd - 100) / 100;
			q = std::max(q, want);
		}
	}
	// World with a longer draw distance: more road and scenery per picture than the board's CPU can do in its two vblanks
	// (England at 400 %: the race clock ran a third slower). The same headroom as USA gets - while a race scene is on:
	// the race, the attract mode's demo and the finish (modes 4, 2 and 5). Not in the selection screens (mode 3): the game
	// begins to load the chosen track's textures in the background as soon as the race is picked, and at three times the
	// clock it got so far before the transmission was chosen that it had written over that screen's own sheet (title and
	// both signs showed a wall of the chosen track; with any race but the two at the ends of the wheel's travel).
	if (m_world && auto_overclock && dd > 100)
		if (const uint32_t fa = world_flags_addr())
		{
			const uint32_t mode = m_ram0[fa - 1];
			if (mode == 4 || mode == 2 || mode == 5) q = std::max(q, dd >= 500 ? 16 : dd >= 300 ? 12 : 8);
		}
	// Off Road Challenge: the same headroom while a scene is drawn (demo race, race, its end)
	if (m_offroad && auto_overclock && dd > 100)
	{
		const uint32_t mode = offroad_mode();
		if (mode == 1 || mode == 3 || mode == 4) q = std::max(q, dd >= 500 ? 16 : dd >= 300 ? 12 : 8);
	}
	m_oc_q4 = q;
}

namespace {
double host_ms()
{
	return double(os::ticks()) * 1000.0 / double(os::tick_rate());
}
}

// The game shows a new picture every FRAMRATE + 1 vblanks at best (two in a race: FRAMRATE 1). Its main loop does the frame's
// work, waits at MWAIT0 until INFRAMES, the vblanks counted since the last picture, has reached FRAMRATE, sets CLEARRDY, and the
// next vblank interrupt swaps the pages. When the work is not done by then the picture comes a vblank later: three vblanks
// instead of two, the motion stutters. The machine does that now and then (San Francisco: 7 % of a race's frames); a longer
// draw distance, which is more work per frame, would do it most of the time.
//
// What this does, and what it does not. Right before the vblank interrupt at which a picture is due (INFRAMES >= FRAMRATE)
// but not requested (CLEARRDY still 0), the main CPU executes the instructions the frame's work still needs, up to four
// frames' worth, while the emulated clock stands still: the cycle count that times the sound board, the A-D converter and
// the CPU's timer registers does not advance, no interrupt is raised in between, and no vblank is added. So:
//  * emulated time is untouched. Everything the game times, it times in vblanks (the interrupt counts INFRAMES, the one
//    second timer, the race countdown, GAME_TIMER, the watchdog; the processes sleep in game frames and scale every movement
//    by NFRAMES): the same number per second as before, at the same moments.
//  * the CPU is, for that frame, faster than the machine's. That is the point, and the only difference: a frame that the
//    machine's CPU delivers a vblank late is delivered in time, with NFRAMES 2 instead of 3. The game then integrates that
//    stretch of the race in steps of 2 vblanks instead of one of 3: the same race time, a slightly different trajectory, and
//    from then on a different sequence of game frames than the machine's (the random numbers, drawn per frame, with it).
//  * a frame that is in time is not touched at all: its instructions, and the points where the interrupts fall in them, are
//    exactly the machine's. With the original draw distance a stretch of a race without slowdowns is bit-identical to mode 0
//    (tools: STATELOG in the headless tool; results in docs/PERFORMANCE.md).
//  * it is deterministic: the limit is counted in instructions, not in host time (unless steady_budget_ms is set).
// Mode 2 did the same before every vblank, also when nothing was due. That keeps the cadence as well but moves the frame's
// work in front of the first vblank, so that the interrupt's side effects (switches, palette queue) are seen a vblank later
// by the part of the frame that used to run after it: not the machine's order of events, and the reason it was replaced.
void MidVUnit::catch_up()
{
	if (steady_cadence <= 0 || !m_framrate_addr || !m_idle_flag_addr || !m_mwait0_pc) return;
	const uint32_t rate = m_ram0[m_framrate_addr];
	if (rate < 1 || rate > 4) return;                             // no governor: the pace is the CPU's own (selection screens, logos)
	auto waiting = [&] {
		if (m_ram0[m_idle_flag_addr] != 0) return true;           // CLEARRDY: the swap is requested
		const uint32_t pc = m_cpu->pc();
		return pc >= m_mwait0_pc && pc <= m_mwait0_pc + 2;        // MWAIT0: the work is done, the governor holds the frame
	};
	const bool due = m_ram0[m_framrate_addr - 1] >= rate;         // INFRAMES: the picture is due at this vblank
	if (waiting() || (!due && steady_cadence != 2)) return;
	const double spent0 = (perf_cpu_ms - perf_feed_ms) - m_frame_cpu0, t0 = host_ms(), feed0 = perf_feed_ms;
	PerfTimer pt(perf_cpu_ms);
	const int chunk = 3000;
	int budget = int(double(CPU_HZ) / m_refresh_hz) * (steady_cadence == 2 ? 8 : 4);
	while (budget > 0 && !waiting())
	{
		// (optional, off by default: the interpreter's own time, without what the video backend takes inside the CPU's hooks)
		if (steady_budget_ms > 0 && spent0 + (host_ms() - t0) - (perf_feed_ms - feed0) > steady_budget_ms + (due ? 2.0 : 0.0)) break;
		const int ran = m_cpu->run(chunk);
		instr_total += uint64_t(ran); instr_extra += uint64_t(ran);
		budget -= chunk;
	}
	if (due) { if (waiting()) catchups++; else catchup_fails++; }
}

// The native schedule (steady_cadence 3). The program is not given time slices: after each vblank interrupt it runs on
// until it waits for the next one - the wait loops the idle hooks know (the poll of a word only an interrupt changes, the
// sort that waits for the page swap) and the frame governor at MWAIT0. Emulated time (sound board, A-D converter, the
// CPU's timers) advances per scanline as always and stands still while the program runs, as in catch_up.
// What the CPU's speed decided on the machine is decided here by counting: how many vblanks a game frame takes.
//  * governed (FRAMRATE 1..4: races, attract drive): FRAMRATE + 1, the cadence the game asks for - no slowdowns.
//  * not governed (selection screens, logos; their sequences are counted in game frames): as many as the machine's CPU
//    would have needed for the instructions the frame executed, so they keep their pace.
// The interrupt therefore always falls into a wait, never into the frame's work.
// A program that does not reach a wait (boot, the tests, anything outside the main loop) gets a vblank's instructions
// per vblank like the machine; while the main loop runs, up to eight times that.
// A label of the game's original source (the repository's original-source folder) as an address in the program: known for ROM 4.4 and 4.5,
// whose code is that source's (docs/RECOMPILATION.md). 0: not this version, or no such label.
namespace {
struct UsaLabel { const char *name; uint32_t addr; int code; };
const UsaLabel usa_labels[] = {
#include "usa_labels.inc"
};
}

uint32_t MidVUnit::usa_label(const char *name) const
{
	typedef UsaLabel Label;
	const Label *const labels = usa_labels;
	if (m_rom_version != "4.5" && m_rom_version != "4.4") return 0;
	const Label *lo = labels, *hi = labels + sizeof usa_labels / sizeof *usa_labels;
	while (lo < hi)
	{
		const Label *mid = lo + (hi - lo) / 2;
		const int c = std::strcmp(mid->name, name);
		if (c == 0) return mid->addr;
		if (c < 0) lo = mid + 1; else hi = mid;
	}
	return 0;
}

const char *MidVUnit::usa_label_at(uint32_t addr, uint32_t &off) const
{
	const char *best = nullptr;
	uint32_t at = 0;
	if (m_rom_version != "4.5" && m_rom_version != "4.4") return nullptr;
	for (const UsaLabel &l : usa_labels) if (l.code && l.addr <= addr && (!best || l.addr > at)) { best = l.name; at = l.addr; }
	off = addr - at;
	return best;
}

bool MidVUnit::sync_governor()
{
	const uint32_t rate = m_sync_rate_addr ? m_ram0[m_sync_rate_addr] : m_sync_rate_imm, in = m_ram0[m_sync_in_addr];
	const int64_t done = m_sync_work + (m_sync_chunk - std::max(0, m_cpu->icount()));
	if (m_sync_need == ~0u)
	{
		const int64_t per_vblank = int64_t(double(CPU_HZ) / m_refresh_hz) * m_oc_q4 / 4;
		m_sync_need = (rate >= 1 && rate <= 4) ? rate : uint32_t(std::min<int64_t>(done / per_vblank, 12));
		// a frame per vblank: in a race only (_MODE's main mode MGAME; the word's address is ROM 4.5's and 4.4's)
		m_nr_factor = 1;
		// (the page swap after the governor takes a vblank itself: FRAMRATE + 1 vblanks a frame in the original)
		if (native_rate && m_nr_exec_pc != ~0u && rate >= 1 && rate <= 4 && (m_ram0[0xC8F5] & 0xF) == 4) { m_nr_factor = rate + 1; m_sync_need = 0; }
	}
	if (int32_t(in) < int32_t(m_sync_need)) { sync_hold(); m_cpu->skip_rest_of_slice(); return true; }
	m_sync_need = ~0u;
	m_sync_work -= done;
	m_sync_alive = 120;
	// (a frame per vblank: the game's own comparison with FRAMRATE, three words, is passed over)
	if (m_nr_factor > 1) { native_rate_frames++; m_cpu->set_pc(m_mwait0_pc + 3); return true; }
	return false;
}

// A game frame per vblank (native_rate): the places in the fast processes that do something once a call where the
// original's call stands for F = m_nr_factor vblanks. Each is a hook before one instruction; while a fast process
// runs (NFRAMES 1) the hook changes a register so that F calls do what one call of the original does - a share per
// call becomes the F-th root of the original's, a step per call the F-th part of it. Read from the source
// (PERFORMANCE.md, "A game frame per vblank in races"); the words are checked, a place that differs is left out.
namespace {
enum NrKind : uint8_t {
	kNrRecovery = 1,   // GETDIR: the body and the way of travel turn towards each other by a share of the slip a call
	kNrMomentum,       // GETDIR: the body's turn carries over to the next call by a share (in a skid)
	kNrSpin,           // CARSPIN: the timed spin turns the body by CARDROT a call
	kNrSuspension,     // CAR_ROAD_COLL: each suspension point moves by its fall's speed a call
	kNrAirGravity,     // GETSPD: in the air the fall's speed grows by 4 x NFRAMES, and the car moves by it a call (OVELADD)
	kNrJoltMark,       // PLYRSPD: an upshift doubles the throttle for one call...
	kNrJoltApply,      // ...which the original's call holds for F vblanks
	kNrSoftYaw,        // SOFTCURB: at the curb the body turns towards the road by up to 0.1 a call
	kNrSoftVel,        // SOFTCURB: the way of travel the same
	kNrCamRot,         // CAMROT: the camera turns towards the road by up to 0.1 a call
	kNrCamSmooth,      // CAM3RD: the camera follows the way of travel by a fifth of the difference a call
	kNrCamAverage,     // CAMMATAVG: the first person camera's matrix keeps a fifth of the one before a call
	kNrZoom,           // ZOOMUP: a change of view moves the camera by a step a call
	kNrLeanX,          // LEAN: the body's nod from the change of speed a call, smoothed by a quarter
	kNrLeanZ,          // LEAN: the body's roll from the change of heading a call, smoothed by a half
	kNrCollide,        // COLSCC (main loop): all collisions - car against car, signs, trees, debris, animals - are looked
	                   // for once a frame, at the car's place then: every F-th vblank only, at the original's moments
	                   // (at every vblank a car met signs that the original's steps of two vblanks pass over)
	kNrLead,           // PLYRSPD: the car moves along its way of travel after the call has turned it - the original for
	                   // F vblanks in the new direction: here the direction is led by (F-1)/2 of this call's turn.
	                   // (The way it moves is the body's direction before the call, turned by CARDROT, and then by the
	                   // way of travel against the body: what else turned the body this call - its recovery towards
	                   // the way of travel, the curb - comes into the move one call later, in the original F vblanks.)
	kNrWall,           // CURBCOL0: a car outside the road's bounds (INBOUNDZ, DRONINBZ) is thrown back, its way of travel
	                   // reflected with a kick of at least 0.03, a drone loses a fifth of its speed - once a contact
	                   // the original finds at its steps: here too only at every F-th vblank
	kNrRacerSteer,     // RACER_LP: an opponent steers by at most 0.09 a call
	kNrRoadBrake,      // GETRDOFFSET: an opponent close behind the player slows to 80 % and more of its speed a call
	kNrEveryF,         // a count of calls (an opponent's times for a change of power, a psycho driver's): counted at
	                   // every F-th vblank only (the decrement is passed over in between)
	kNrRandom,         // RHO: a weaving oncomer changes its weave by chance, 1 in 100 or 200 a call: no chance in between
	kNrWeave,          // RHO: its weave's angle steps by RHO_THETA_DELTA a call
	kNrThrottle,       // RHO, SIGMA: traffic opens its throttle by 1 % a call
	kNrTrainSpeed,     // RROAD: the train's speed goes up or down by about 1 % a call (THE_TRAIN_SPEED)
	kNrSignFall,       // COLLA SIGNFALL: a sign hit falls by R7 a call (set once, as the process starts)
	kNrTextAdd,        // TEXT_ADD: a text lives TEXT_TIKS frames - from a process at the original's pace that many of
	                   // ITS frames, F vblanks each (BLINK_FREEBE's "FREE GAME FOR 1ST PLACE", added anew each call for
	                   // 1 frame, was seen at every other vblank only: the user, 12 December 2026, "flackert am Spielstart")
	kNrTextTik,        // ...so such a text counts a tik at every F-th time it is drawn only. (Not RC x F at TEXT_ADD: then
	                   // the old copy, still there as the process adds the next, drew its shadow over the new one's face.)
	kNrSmokeAnim,      // SMOKE_PROC (fast since 12 December 2026: at the original's pace its puffs, placed in the world,
	                   // stood still for a vblank while the camera went on, and were cut flat at every other vblank):
	                   // a puff's next picture at every F-th vblank only...
	kNrSmokeDrift,     // ...its drift back of 50 a call (the rest of its move is by NFRAMES)...
	kNrSmokeHold,      // ...and the count to the next puff, and the next puff, at every F-th vblank only
	kNrCamExact,       // DIRQ: the camera's matrix for the picture from its angles exactly. The game makes it with _SINE and
	                   // _COSI (MATH.ASM), which round the angle to 1/1024 of a turn: in a bend the original turns 3 to 4 of
	                   // those steps a frame, here 1.8 a vblank - 1 or 2 by turns, and the world on the screen moved by half a
	                   // step and a whole one in turn (the user, 12 December 2026: "Drehungen so sprunghaft").
	kNrCamBack,        // ...and back to the game's own matrix when DIRQ is done: the game goes on with it (the drive was
	                   // another one with the exact matrix left in place).
};
}

void MidVUnit::nr_find_sites()
{
	for (int i = 80; i < 120; i++) m_cpu->hook_pc[i] = ~0u;
	m_nr_sites.clear();
	m_nr_site_lo = ~0u; m_nr_site_hi = 0;
	m_nr_jolt = 0; m_nr_jolt_now = false;
	m_nr_text.clear();
	m_nr_cam_swapped = false;
	if (m_nr_sleep_pc == ~0u || (m_rom_version != "4.5" && m_rom_version != "4.4")) return;
	static const struct { const char *label; int off; uint32_t word; uint8_t kind; } sites[] = {
		{"GETDIR1", 13, 0x0B850002u, kNrRecovery},     // NEGF R2,R5 (after MPYF 0.095,R2)
		{"GETDIR1", 26, 0x01800004u, kNrMomentum},     // ADDF R4,R0
		{"CARSPIN", 11, 0x1441052Cu, kNrSpin},         // STF R1,*+AR5(CARYROT)
		{"PC2B", 0, 0x01C10001u, kNrSuspension},       // ADDF *+AR0(CARPY),R1
		{"GETSPD", 4, 0x01C00412u, kNrAirGravity},     // ADDF *+AR4(OVELY),R0
		{"PLYRSPD", 13, 0x04600333u, kNrJoltMark},     // CMPF 1.4,R0 (after MPYF 2,R0)
		{"PLYRSPD01", 0, 0x0821C8F5u, kNrJoltApply},   // LDI @_MODE,R1
		{"SOFT11", 0, 0x01C6052Cu, kNrSoftYaw},        // ADDF *+AR5(CARYROT),R6
		{"SOFT21", 0, 0x01C5052Du, kNrSoftVel},        // ADDF *+AR5(CARVROT),R5
		{"CAMROT2", 0, 0x20800301u, kNrCamRot},        // ADDF R1,R3,R0
		{"CAM3RD", 23, 0x01A09807u, kNrCamSmooth},     // ADDF @_CAMERARAD+Y,R0 (after MPYF 0.20,R0)
		{"CAMAVG", -1, 0x01810000u, kNrCamAverage},    // ADDF R0,R1
		{"ZOOMUP", 6, 0x0422E89Du, kNrZoom},           // CMPF @ZOOMDG,R2 (the two ways after the delayed branch)
		{"ZOOMUP1", 0, 0x0422E89Du, kNrZoom},
		{"LEAN", 6, 0x01860000u, kNrLeanX},            // ADDF R0,R6
		{"LEAN", 42, 0x01850000u, kNrLeanZ},           // ADDF R0,R5
		{"COLSCC", 0, 0x0820C8F5u, kNrCollide},        // LDI @_MODE,R0
		{"PLYRSPD", 77, 0x082A005Bu, kNrLead},         // LDI @MATRIXBI,AR2 (R2 = CARVROT - CARYROT)
		{"CURBCOL0", 0, 0x0840040Fu, kNrWall},         // LDI *+AR4(OID),R0
		{"DRONEGO", 19, 0x082A005Bu, kNrLead},         // LDI @MATRIXBI,AR2 (the other cars)
		{"ROADTRAK1", 40, 0x0FA00000u, kNrRacerSteer}, // PUSHF R0 (after the limits of +-0.09)
		{"GETRDOFFSET", 32, 0x0A410526u, kNrRoadBrake},// MPYF *+AR5(CARSPEED),R1
		{"GETPOWER", 2, 0x18600001u, kNrEveryF},       // DEC CATCHTIME
		{"GETSURGE", 1, 0x18600001u, kNrEveryF},       // DEC SURGETIME
		{"SIGMA_LP", 11, 0x18600001u, kNrEveryF},      // DEC DELTA_PSTAT
		{"DONTABORT", 2, 0x6A040009u, kNrRandom},      // BNC (after RANDPER 100)
		{"III", 2, 0x6A040003u, kNrRandom},            // BNC (after RANDPER 200)
		{"III4", 2, 0x62009561u, kNrWeave},            // CALL NORMIT (R2 = RHO_THETA + RHO_THETA_DELTA)
		{"LLL88", 12, 0x0462E333u, kNrThrottle},       // CMPF MIN_THROTTLE,R2 (after MPYF 1.01,R2)
		{"NOYELL", 64, 0x0462E333u, kNrThrottle},
		{"CARFLP", 58, 0x05E10118u, kNrTrainSpeed},    // FLOAT TRAIN_SPEED_MAX,R1 (R0 = THE_TRAIN_SPEED x about 1.01)
		{"SLOWDOWN", 2, 0x05E100AAu, kNrTrainSpeed},   // FLOAT TRAIN_SPEED_MIN,R1 (R0 = THE_TRAIN_SPEED x 0.99)
		{"SIGNFALL", 0, 0x07668000u, kNrSignFall},     // LDF 0,R6
		{"TEXT_ADD", 15, 0x155B0007u, kNrTextAdd},     // STI RC,*+AR0(TEXT_TIKS)
		{"ISFROZEN", 4, 0x18600001u, kNrTextTik},      // SUBI 1,R0 (R0 = TEXT_TIKS of the text in AR4)
		{"SMPUFFLP1", 3, 0x0849001Eu, kNrSmokeAnim},   // LDI *+AR0(OUSR1),AR1
		{"SMOKE_PUFFLP", 18, 0x17E05480u, kNrSmokeDrift}, // SUBF 50,R0
		{"SMOKE_CONT", 0, 0x04E60000u, kNrSmokeHold},  // CMPI 0,R6
		{"DIRQ", 0, 0x0F240000u, kNrCamExact},         // PUSH R4
		{"MWAIT", 19, 0x62004F38u, kNrCamBack},        // CALL TIMEREC, after CALL DIRQ (CUSA.ASM)
	};
	int slot = 80;
	for (const auto &s : sites)
	{
		const uint32_t base = usa_label(s.label);
		const uint32_t pc = base ? uint32_t(int64_t(base) + s.off) : ~0u;
		if (pc >= m_ram0.size() || m_ram0[pc] != s.word || slot >= 120)
		{
			if (std::getenv("USAHOOK_LOG")) std::fprintf(stderr, "native rate: %s%+d not found%c", s.label, s.off, 10);
			continue;
		}
		m_nr_sites.push_back({pc, s.kind});
		m_cpu->hook_pc[slot++] = pc;
		m_nr_site_lo = std::min(m_nr_site_lo, pc); m_nr_site_hi = std::max(m_nr_site_hi, pc);
	}
}

bool MidVUnit::nr_correct(uint8_t kind)
{
	if (kind == kNrCollide)
	{
		// (to the RETS at COLSCCX)
		if (m_nr_factor <= 1 || native_rate_frames % m_nr_factor == 0) return false;
		m_cpu->set_pc(usa_label("COLSCCX"));
		return true;
	}
	if (kind == kNrWall)
	{
		// (back to the caller of INBOUNDZ / DRONINBZ: the RETS at CURBCKLX)
		if (m_nr_factor <= 1 || m_ram0[m_framrate_addr - 2] != 1 || native_rate_frames % m_nr_factor == 0) return false;
		m_cpu->set_pc(usa_label("CURBCKLX"));
		return true;
	}
	if (kind == kNrSignFall)
	{
		// (a new process starts with the NFRAMES of its creator, and runs every vblank from its first SLEEP on)
		if (m_nr_factor > 1) m_cpu->set_reg_float(7, m_cpu->reg_float(7) / double(m_nr_factor));
		return false;
	}
	if (kind == kNrCamExact)
	{
		// (_CAMERARAD at RAM0+6, _CAMERAMATRIX at RAM0+9: DIRQ.EQU. The matrix is put back only where it is the rounded one
		// FIND_MATRIX makes of the angles - not a camera that smooths its matrix (CAMMATAVG) - and only for the picture: the
		// game makes it anew from the angles before it uses it next.)
		if (m_nr_factor <= 1) return false;
		constexpr uint32_t rad = 0x809806u, mat = 0x809809u;
		const double kStep = 6.283185307179586 / 1024.0;
		auto rounded = [&](double x, bool cosine) {
			double a = cosine ? x + 1.5707963267948966 : x;
			if (a < 0) a = -a + 3.141592653589793;   // (SINE0: the negative case - sin(-a + pi) is sin(a))
			const int i = int(std::floor(a / kStep + 0.5)) & 0x3FF;
			return std::sin(double(i) * kStep);
		};
		double s[3], c[3], sq[3], cq[3];
		for (int k = 0; k < 3; k++)
		{
			const double a = c3x_to_double(ram_peek(rad + uint32_t(k)));
			if (!(std::fabs(a) < 100.0)) return false;
			s[k] = std::sin(a); c[k] = std::cos(a); sq[k] = rounded(a, false); cq[k] = rounded(a, true);
		}
		// (FIND_MATRIX, MATH.ASM: X, Y, Z = 0, 1, 2)
		auto find_matrix = [](const double *S, const double *C, double *m) {
			m[0] = C[2] * C[1]; m[1] = S[2] * C[1]; m[2] = -S[1];
			m[3] = S[0] * S[1] * C[2] - C[0] * S[2]; m[4] = S[0] * S[1] * S[2] + C[0] * C[2]; m[5] = S[0] * C[1];
			m[6] = C[0] * S[1] * C[2] + S[0] * S[2]; m[7] = C[0] * S[1] * S[2] - S[0] * C[2]; m[8] = C[0] * C[1];
		};
		double q[9], e[9];
		find_matrix(sq, cq, q); find_matrix(s, c, e);
		for (int k = 0; k < 9; k++) if (std::fabs(c3x_to_double(ram_peek(mat + uint32_t(k))) - q[k]) > 2e-4) return false;
		for (int k = 0; k < 9; k++)
		{
			uint32_t &w = m_iram_page[mat + uint32_t(k) - 0x809000u];   // (on-chip RAM: not ram_poke's)
			m_nr_cam_round[k] = w; w = c3x_float(e[k]);
		}
		m_nr_cam_swapped = true;
		return false;
	}
	if (kind == kNrCamBack)
	{
		if (m_nr_cam_swapped) for (int k = 0; k < 9; k++) m_iram_page[0x809809u + uint32_t(k) - 0x809000u] = m_nr_cam_round[k];
		m_nr_cam_swapped = false;
		return false;
	}
	if (kind == kNrTextAdd)
	{
		// (NFRAMES above 1: a process held to the original's pace. Not the main loop's or a fast process's texts.)
		if (m_nr_factor > 1 && m_ram0[m_framrate_addr - 2] > 1) m_nr_text[m_cpu->reg(8)] = 0;
		else m_nr_text.erase(m_cpu->reg(8));
		return false;
	}
	if (kind == kNrTextTik)
	{
		// (the tik is passed over by adding it to R0 first)
		const auto it = m_nr_text.find(m_cpu->reg(12));
		if (it == m_nr_text.end()) return false;
		if (m_nr_factor <= 1) { m_nr_text.erase(it); return false; }
		if (++it->second % m_nr_factor != 0) m_cpu->set_reg(0, m_cpu->reg(0) + 1);
		return false;
	}
	// (only in a fast process of a race run a frame per vblank: there NFRAMES is 1, everywhere else the original's)
	if (m_nr_factor <= 1 || m_ram0[m_framrate_addr - 2] != 1) { if (kind == kNrJoltApply) { m_nr_jolt = 0; m_nr_jolt_now = false; } return false; }
	const bool between = native_rate_frames % m_nr_factor != 0;   // (a vblank the original has no call at)
	if (kind == kNrEveryF)
	{
		if (!between) return false;
		m_cpu->set_pc(m_cpu->pc() + 1);   // (BNN / BGE then go by the count as loaded: not below 0)
		return true;
	}
	if (kind == kNrRandom) { if (between) m_cpu->set_reg(21, m_cpu->reg(21) & ~1u); return false; }   // (carry clear: BNC goes)
	if (kind == kNrSmokeAnim)
	{
		// (on to the move: LDI @MATRIXAI,AR2, five words on)
		if (!between) return false;
		m_cpu->set_pc(m_cpu->pc() + 5);
		return true;
	}
	if (kind == kNrSmokeHold)
	{
		// (with puffs left: to the SLEEP at KLUDGE_MO+1, past the count and the new puff; none left: the process ends)
		if (!between || m_cpu->reg(6) == 0) return false;
		m_cpu->set_pc(usa_label("KLUDGE_MO") + 1);
		return true;
	}
	if (kind == kNrSmokeDrift) { m_cpu->set_reg_float(0, m_cpu->reg_float(0) + 50.0 * (1.0 - 1.0 / double(m_nr_factor))); return false; }
	const double F = double(m_nr_factor);
	auto rf = [&](int r) { return m_cpu->reg_float(r); };
	auto setf = [&](int r, double v) { m_cpu->set_reg_float(r, v); };
	auto memf = [&](uint32_t a) { return c3x_to_double(ram_peek(a)); };
	auto root = [&](double share) { return std::pow(std::max(0.0, share), 1.0 / F); };   // a share per call, as F calls give it
	const uint32_t ar5 = m_cpu->reg(13);
	switch (kind)
	{
	case kNrRecovery:
	{
		// the slip falls by 1 - 3a a call (a = 0.0475: the body turns back by a, the way of travel by 2a)
		const double a = 0.095001 / 2, an = (1.0 - root(1.0 - 3.0 * a)) / 3.0;
		setf(2, rf(2) * an / a);
		m_nr_vrot_blk = ar5; m_nr_vrot_old = memf(ar5 + 0x2D); m_nr_yrot_old = memf(ar5 + 0x2C);   // (for kNrLead)
		break;
	}
	case kNrMomentum:
	{
		// CARDROT' = steering + c x CARDROT, c from the skid and the throttle: c becomes its F-th root, and the steering
		// that goes into it is cut so that the turn it settles at stays the same (a turn per vblank, CARDROT / F)
		const double c = memf(ar5 + 0x25) * 0.699951 * ((memf(ar5 + 0x24) * 0.5 + 0.5) * 1.200195);
		if (c <= 0) break;
		const double b = root(c), g = std::fabs(1.0 - c) > 1e-9 ? (1.0 - b) / (1.0 - c) : 1.0 / F;
		setf(4, b * memf(ar5 + 0x2E) + (g - 1.0) * rf(0));
		break;
	}
	case kNrSpin:
	{
		const double yrot = memf(ar5 + 0x2C);
		setf(1, yrot + (rf(1) - yrot) / F);
		break;
	}
	case kNrSuspension:
	{
		// The fall's speed v is a way per F vblanks; its growth this call (R2, five times it off the low gravity
		// pieces) is already scaled by NFRAMES. F steps of v/F + acc (F-1)/2F make the original's step v + F acc.
		// No further than the road (R0), as the original's limit.
		const uint32_t oid = m_cpu->reg(4);
		const double acc = (oid == 0 || oid == 0x330) ? rf(2) : 5.0 * rf(2);
		setf(1, std::min(rf(1) / F + acc * (F - 1.0) / (2.0 * F), rf(0)));
		break;
	}
	case kNrLead:
		if (m_nr_vrot_blk == ar5)
		{
			const double pi2 = 2.0 * 3.14159265358979;
			const double turn = std::remainder(memf(ar5 + 0x2D) - m_nr_vrot_old, pi2);
			const double body = std::remainder(memf(ar5 + 0x2C) - m_nr_yrot_old - memf(ar5 + 0x2E), pi2);   // (not by CARDROT)
			setf(2, rf(2) + turn * (F - 1.0) / 2.0 - body * (F - 1.0));
		}
		m_nr_vrot_blk = 0;
		break;
	case kNrRacerSteer: setf(0, std::clamp(rf(0), -0.089996 / F, 0.089996 / F)); break;
	case kNrRoadBrake: setf(1, root(rf(1))); break;
	case kNrWeave: setf(2, rf(2) - memf(m_cpu->reg(15) + 0x24) * (1.0 - 1.0 / F)); break;
	case kNrThrottle: setf(2, rf(2) / 1.009766 * root(1.009766)); break;
	case kNrTrainSpeed:
	{
		const double v = memf(ram_peek(usa_label("SLOWDOWN")) & 0xFFFFu);   // THE_TRAIN_SPEED (LDF @THE_TRAIN_SPEED,R0)
		if (v > 0) setf(0, v * root(rf(0) / v));
		break;
	}
	case kNrAirGravity: setf(0, rf(0) / F); break;   // (the speed it is added to is a way per vblank here)
	case kNrJoltMark: m_nr_jolt = m_nr_factor - 1; m_nr_jolt_now = true; break;
	case kNrJoltApply:
		if (m_nr_jolt_now) m_nr_jolt_now = false;
		else if (m_nr_jolt) { setf(0, rf(0) * 2.0); m_nr_jolt--; }
		break;
	case kNrSoftYaw:
		setf(6, std::clamp(rf(6), -0.100006 / F, 0.100006 / F));
		break;
	case kNrSoftVel:
	case kNrCamRot: { const int r = kind == kNrSoftVel ? 5 : 1; setf(r, std::clamp(rf(r), -0.100006 / F, 0.100006 / F)); break; }
	case kNrCamSmooth: setf(0, rf(0) * (1.0 - root(1.0 - 0.200012)) / 0.200012); break;
	case kNrCamAverage:
	{
		const double w = root(0.200012);
		setf(0, rf(0) / 0.800049 * (1.0 - w));
		setf(1, rf(1) / 0.200012 * w);
		break;
	}
	case kNrZoom:
	{
		// ZOOMUP: LDF @ZOOMDD,R2 / ... / LDF @ZOOMH,R1 / ADDF @ZOOMHD,R1 / ADDF @ZOOMD,R2 (the addresses from the words)
		const uint32_t z = usa_label("ZOOMUP");
		const uint32_t dd = m_ram0[z] & 0xffff, h = m_ram0[z + 3] & 0xffff, hd = m_ram0[z + 4] & 0xffff, d = m_ram0[z + 5] & 0xffff;
		setf(1, memf(h) + memf(hd) / F);
		setf(2, memf(d) + memf(dd) / F);
		break;
	}
	case kNrLeanX:
	case kNrLeanZ:
	{
		// x' = k (x + in), in = the change of speed / heading this call: k becomes its F-th root, and the input is
		// scaled so that the lean it settles at stays the same
		const double k = kind == kNrLeanX ? 0.25 : 0.5, al = root(k);
		const int x = kind == kNrLeanX ? 6 : 5;
		setf(x, rf(x) * al / k);
		setf(0, rf(0) * F * (1.0 - al) / (1.0 - k));
		break;
	}
	default: break;
	}
	return false;
}

void MidVUnit::sync_hold()
{
	m_sync_left = std::max(0, m_cpu->icount());
	m_sync_hold = true;
}

bool MidVUnit::run_to_hold(int64_t budget)
{
	m_slice_len = 0;
	m_sync_hold = false;
	// While the main loop runs, emulated time stands still during the program's run: nothing it reads depends on how
	// far into the vblank it is (the A-D converter's results are delivered at its waits, see run_frame; the CPU's timer
	// is read only for the game's own profiling), so the run is one piece, stopped by a wait alone. Outside the main loop
	// (boot, the tests) time goes with the instructions, so that its delay loops and polls see the devices answer.
	const bool frozen = m_sync_alive > 0;
	while (budget > 0 && !m_sync_hold)
	{
		m_sync_chunk = int(std::min<int64_t>(budget, frozen ? 0x7fffffff : m_adc_event != ~0ull ? 1000 : 5000));
		m_sync_left = 0;
		int ran;
		{ PerfTimer pt(perf_cpu_ms); ran = m_cpu->run(m_sync_chunk); }
		ran -= m_sync_left;   // (after the call: the hook that held the program sets it)
		m_sync_chunk = 0;
		instr_total += uint64_t(ran);
		m_sync_work += ran;
		budget -= std::max(ran, 1);
		if (m_cpu->crashed || frozen) break;
		// emulated time goes with the instructions as far as this vblank's time reaches (run_frame takes what was used
		// here off the scanlines that follow), so that what the program waits for outside the hooked loops - the A-D
		// converter, an answer of the sound board - arrives
		const uint64_t adv = std::min<uint64_t>(uint64_t(ran) * 4 / uint64_t(m_oc_q4), m_sync_ahead_max > m_sync_ahead ? m_sync_ahead_max - m_sync_ahead : 0);
		m_cycles_total += adv;
		m_sync_ahead += adv;
		if (m_adc_event != ~0ull && (m_cycles_total >= m_adc_event || m_sync_ahead >= m_sync_ahead_max))
		{
			m_adc_event = ~0ull;
			adc_conversion_done();
		}
		sync_dcs();
	}
	return m_sync_hold;
}

int MidVUnit::run_cpu(int cycles)
{
	int used;
	{
		PerfTimer pt(perf_cpu_ms);
		// overclock: the CPU gets m_oc_q4 / 4 times the instructions in the same emulated time
		if (dbg_cpu_div > 1)
		{
			instr_total += uint64_t(m_cpu->run(std::max(1, cycles / dbg_cpu_div)));
			sync_dcs();
			return cycles;
		}
		const int ran = m_cpu->run(cycles * m_oc_q4 / 4);
		instr_total += uint64_t(ran);
		used = std::max(ran * 4 / m_oc_q4, std::min(cycles, ran));
	}
	if (m_pchist_on) m_pchist[m_cpu->pc() >> 2]++;
	sync_dcs();
	return used;
}

// bring the DCS up to the main CPU's current time
void MidVUnit::sync_dcs()
{
	if (!m_dcs)
		return;
	uint64_t now = now_cycles();
	if (now <= m_dcs_synced)
		return;
	double delta = double(now - m_dcs_synced) * (Dcs1::ADSP_CLOCK / double(CPU_HZ));
	m_dcs_synced = now;
	if (dcs_pipelined()) { m_dcs_worker->advance_delta(delta); return; }   // (the worker keeps `ahead`: DcsWorker::run_item)
	double use = std::max(0.0, delta - m_dcs_ahead);
	m_dcs_ahead = std::max(0.0, m_dcs_ahead - delta);
	if (use <= 0)
		return;
	if (m_dcs_worker)
	{
		m_dcs_worker->advance(use);
		return;
	}
	PerfTimer pt(perf_dcs_ms);
	m_dcs->advance(use);
}

// end of an emulated frame: let the worker catch up and pass its sound output on, in the order it was produced
void MidVUnit::dcs_end_frame()
{
	if (!m_dcs_worker)
		return;
	// (a frame behind: what the worker has made so far; the rest comes with the next frame - the DSP's work overlaps the
	//  main CPU's then. Its slices and the commands still reach it in the same order: the sound is the same.)
	dcs_deliver(!dcs_pipelined());
}

void MidVUnit::dcs_deliver(bool drain)
{
	if (!m_dcs_worker)
		return;
	if (drain) m_dcs_worker->drain();
	perf_dcs_ms += m_dcs_worker->take_busy_ms();
	{
		std::lock_guard<std::mutex> g(m_aud_mx);
		m_aud_ev_out.swap(m_aud_ev);
		m_aud_pcm_out.swap(m_aud_pcm);
	}
	size_t off = 0;
	for (const AudioEvent &e : m_aud_ev_out)
	{
		if (e.enable < 0)
		{
			if (on_audio) on_audio(m_aud_pcm_out.data() + off, e.count, e.rate);
			off += size_t(e.count);
		}
		else if (on_audio_enable)
			on_audio_enable(e.enable != 0);
	}
	m_aud_ev_out.clear();
	m_aud_pcm_out.clear();
}

// host -> DCS command byte: make sure the previous byte was consumed first (real hardware
// has a far tighter host/DSP interleave than our per-scanline slices)
void MidVUnit::dcs_write(uint8_t d)
{
	if (!m_dcs)
		return;
	sync_dcs();
	if (dcs_pipelined()) { m_dcs_worker->write(d); return; }   // (in order after the slices: DcsWorker::run_item)
	dcs_direct();   // the latch state below must include every slice queued so far
	for (int guard = 0; m_dcs->input_full() && guard < 100; guard++)
	{
		m_dcs->advance(100);
		m_dcs_ahead += 100;
	}
	m_dcs->data_w(d);
}

uint64_t MidVUnit::now_cycles() const
{
	return m_cycles_total + uint64_t(std::max(0, m_slice_len * m_oc_q4 / 4 - std::max(0, m_cpu->icount())) * 4 / m_oc_q4);
}

// ---------------------------------------------------------------------------------------
// bus
// ---------------------------------------------------------------------------------------

uint16_t MidVUnit::pic_status()
{
	if (!(m_pic_latch & 0xf00)) return 0;
	m_pic_latch -= 0x100;
	return 0x8000;
}

uint8_t MidVUnit::pic_read() const
{
	if (m_pic_latch & 0xf00) return uint8_t(m_pic_latch);
	return m_pic_index < m_pic_total ? 0xff : 0;
}

void MidVUnit::pic_write(uint8_t data)
{
	m_pic_latch = (data & 15) | 0x480;
	if (!(data & 0x10)) return;
	const int cmd = m_pic_state ? (m_pic_state & 15) : (m_pic_latch & 15);
	switch (cmd)
	{
	case 0:
		if (m_pic_index < m_pic_total) m_pic_latch = 0x400 | m_pic_buffer[m_pic_index++];
		break;
	case 1:
		if (m_pic_index < m_pic_total) m_pic_latch = 0x400 | m_pic_buffer[m_pic_index++];
		else { std::copy(std::begin(m_pic_data), std::end(m_pic_data), m_pic_buffer); m_pic_total = 16; m_pic_index = 0; }
		break;
	case 3:
	{
		os::LocalTime now = os::local_time();
		if (fixed_clock) { now = os::LocalTime{}; now.year = 1996; now.month = 11; now.day = 11; now.day_of_week = 1; now.hour = 12; }
		const int t[7] = {now.second, now.minute, now.hour, now.day_of_week + 1, now.day, now.month, now.year - 1994};
		m_pic_index = 0; m_pic_total = 7;
		for (int i = 0; i < 7; i++) m_pic_buffer[i] = m_pic_time_written ? m_pic_time[i] : uint8_t(((t[i] / 10) << 4) | (t[i] % 10));
		break;
	}
	case 4:
		if (!m_pic_state) { m_pic_state = 0x14; m_pic_time_index = 0; }
		else if (m_pic_state == 0x14) { m_pic_time[m_pic_time_index] = uint8_t(m_pic_latch & 15); m_pic_state = 0x24; }
		else { m_pic_time[m_pic_time_index++] |= uint8_t(m_pic_latch << 4); m_pic_state = m_pic_time_index < 7 ? 0x14 : 0; m_pic_time_written = m_pic_time_index == 7; }
		break;
	case 5:
		if (!m_pic_state) m_pic_state = 0x15;
		else if (m_pic_state == 0x15) { m_pic_addr = uint8_t(m_pic_latch & 15); m_pic_state = 0x25; }
		else if (m_pic_state == 0x25) { m_pic_addr |= uint8_t(m_pic_latch << 4); m_pic_state = 0x35; }
		else if (m_pic_state == 0x35) { m_pic_nvram[m_pic_addr] = uint8_t(m_pic_latch & 15); m_pic_state = 0x45; }
		else { m_pic_nvram[m_pic_addr] |= uint8_t(m_pic_latch << 4); m_pic_state = 0; }
		break;
	case 6:
		if (!m_pic_state) m_pic_state = 0x16;
		else if (m_pic_state == 0x16) { m_pic_addr = uint8_t(m_pic_latch & 15); m_pic_state = 0x26; }
		else { m_pic_addr |= uint8_t(m_pic_latch << 4); m_pic_state = 0; m_pic_index = 0; m_pic_total = 1; m_pic_buffer[0] = m_pic_nvram[m_pic_addr]; }
		break;
	}
}

uint32_t MidVUnit::bus_read(offs_t addr)
{
	if (addr >= 0x900000 && addr < 0x980000)
	{
		raster_sync();
		stat_vram_reads++;
		return m_videoram[addr - 0x900000];
	}
	if (addr >= 0xa00000 && addr < 0xc00000)
	{
		raster_sync();
		size_t o = size_t(addr - 0xa00000) * 2;
		return (uint32_t(m_textureram[o + 1]) << 8) | m_textureram[o];
	}
	if (addr >= 0x9c0000 && addr < 0x9c2000)
		return m_nvram[addr - 0x9c0000];
	if (addr >= 0x9e0000 && addr < 0x9e8000)
		return m_paletteram[addr - 0x9e0000];
	if (addr >= 0x808000 && addr < 0x808080)
	{
		uint32_t off = addr - 0x808000;
		if (off == 0x24 || off == 0x34)
		{
			int which = (off >> 4) & 1;
			double elapsed = double(now_cycles() - m_timer_start[which]) / double(CPU_HZ);
			return uint32_t(int32_t(elapsed * m_timer_rate));
		}
		return m_ctrl[off];
	}
	if (addr >= 0x809800 && addr < 0x80a000)
		return m_iram[addr - 0x809800];
	return io_read(addr);
}

// Words to consecutive addresses, as bus_write would have them one after another (the hand-written routines' writes,
// see c3x_native.ipp). The texture memory's in one go: what bus_write does for each word, the rasteriser's sync and the
// rows' bookkeeping once.
void MidVUnit::bus_write_block(offs_t addr, const uint32_t *data, uint32_t n)
{
	if (m_tw_run || addr < 0xa00000 || addr + n > 0xc00000 || dbg_tex != ~0u)
	{
		for (uint32_t k = 0; k < n; k++) bus_write(addr + k, data[k]);
		return;
	}
	raster_sync();
	stat_tex_writes += n;
	const size_t o0 = size_t(addr - 0xa00000) * 2, o1 = o0 + size_t(n - 1) * 2;
	if (m_gpu)
	{
		if (!m_gseg.empty()) gpu_flush_quads();
		m_tex_lo = std::min(m_tex_lo, int(o0 >> 8));
		m_tex_hi = std::max(m_tex_hi, int(o1 >> 8));
	}
	const bool hold = m_world && world_hold_track_textures;
	for (uint32_t k = 0; k < n; k++)
	{
		const size_t o = o0 + size_t(k) * 2;
		if (hold && sel_hold(o, data[k])) continue;
		m_textureram[o] = uint8_t(data[k]);
		m_textureram[o + 1] = uint8_t(data[k] >> 8);
	}
	m_tex_gen += n;
	texrepl.rows_written(int(o0 >> 8), int(o1 >> 8));
}

void MidVUnit::bus_write(offs_t addr, uint32_t data)
{
	// (the second run of the drawing routine, tween_run: its polygons are taken, nothing else of it reaches a device)
	if (m_tw_run && addr != 0x600000) return;
	if (addr == 0x600000)
	{
		dma_queue_write(data);
		return;
	}
	if (addr >= 0x900000 && addr < 0x980000)
	{
		raster_sync();
		stat_vram_writes++;
		m_videoram[addr - 0x900000] = uint16_t(data);
		if (m_gpu)
		{
			m_cpu_page_writes[(addr - 0x900000) >> 18]++;
			if (!m_gseg.empty()) gpu_flush_quads();
			uint32_t off = addr - 0x900000;
			int pg = (off >> 18) & 1, row = (off >> 9) & 511;
			m_cpu_layer[off] = uint16_t((data & 0x7fff) | 0x8000);
			m_ovl_lo[pg] = std::min(m_ovl_lo[pg], row);
			m_ovl_hi[pg] = std::max(m_ovl_hi[pg], row);
		}
		return;
	}
	if (addr >= 0xa00000 && addr < 0xc00000)
	{
		raster_sync();
		stat_tex_writes++;
		size_t o = size_t(addr - 0xa00000) * 2;
		if (m_world && world_hold_track_textures && sel_hold(o, data)) return;
		if (m_gpu)
		{
			if (!m_gseg.empty()) gpu_flush_quads();
			int row = int(o >> 8);
			m_tex_lo = std::min(m_tex_lo, row);
			m_tex_hi = std::max(m_tex_hi, row);
		}
		if ((dbg_tex & ~1u) == o)
			std::fprintf(stderr, "TEX f%llu texel %06X <- %04X by the instruction at %06X  AR0-7 %06X %06X %06X %06X %06X %06X %06X %06X  R0-3 %08X %08X %08X %08X%c", (unsigned long long)m_frame_count,
			             uint32_t(o), data & 0xffff, m_cpu->pc(), m_cpu->reg(8), m_cpu->reg(9), m_cpu->reg(10), m_cpu->reg(11), m_cpu->reg(12), m_cpu->reg(13), m_cpu->reg(14), m_cpu->reg(15),
			             m_cpu->reg(0), m_cpu->reg(1), m_cpu->reg(2), m_cpu->reg(3), 10);
		m_textureram[o] = uint8_t(data);
		m_textureram[o + 1] = uint8_t(data >> 8);
		m_tex_gen++;
		texrepl.rows_written(int(o >> 8), int(o >> 8));
		return;
	}
	if (addr >= 0x9c0000 && addr < 0x9c2000)
	{
		if (!m_cmos_protected)
			m_nvram[addr - 0x9c0000] = data;
		return;
	}
	if (addr >= 0x9e0000 && addr < 0x9e8000)
	{
		palette_write(addr - 0x9e0000, data);
		return;
	}
	if (addr >= 0x808000 && addr < 0x808080)
	{
		uint32_t off = addr - 0x808000;
		m_ctrl[off] = data;
		if (off == 0x20 || off == 0x30)
		{
			int which = (off >> 4) & 1;
			if (data & 0x40)
				m_timer_start[which] = now_cycles();
			m_timer_rate = (data & 0x200) ? double(CPU_HZ) : 10000000.0;
		}
		return;
	}
	if (addr >= 0x809800 && addr < 0x80a000)
	{
		m_iram[addr - 0x809800] = data;
		return;
	}
	io_write(addr, data);
}

void MidVUnit::palette_write(uint32_t index, uint32_t data)
{
	stat_pal_writes++;
	if (m_gpu)
	{
		if (!m_gseg.empty()) gpu_flush_quads();
		m_pal_lo = std::min(m_pal_lo, int(index));
		m_pal_hi = std::max(m_pal_hi, int(index));
	}
	m_paletteram[index] = data;
	m_palette_rgb[index] = (uint32_t(pal5(data >> 10)) << 16) | (uint32_t(pal5(data >> 5)) << 8) | pal5(data);
	m_pal_gen++;
}

uint32_t MidVUnit::io_read(offs_t addr)
{
	switch (addr)
	{
	case 0x980000: return 0;                        // dma queue entries: always 0
	case 0x980082:                                  // FIFO_STATUS (VUNIT.EQU): 1 FIFO not empty, 2 DMA is plotting
	{
		// Cruis'n USA's ending with the President (HOTTUB.ASM) sets no governor (FRAMRATE 0) and counts its sequences in
		// pictures; with the drawing hardware always free a picture takes one vblank and the ending plays twice as fast, as
		// in MAME (GitHub issue 5, 12 December 2026). Up to 0.1 it had two vblanks a picture throughout, by chance: the
		// game read every DIP switch as 0, "link present", and did a link's work each frame. That pace is kept for the
		// ending and nothing else (the user, 12 December 2026): the game waits for the drawing hardware at the top of its
		// main loop (CUSA.ASM MAINLOOP: FIFO_CLRP, DMA_WT), and there it is busy until the vblank after the page swap -
		// the pace of a race's governor (FRAMRATE 1). The ending: BONUS_WAVE 14 and RACE_MODE RM_SINGLE, as CLINTON_SHOW
		// (BONUS.ASM) leaves them, with the sky and water of HOTTUB_SCENE on in _MODE (MINFIN | MWATER).
		// (In the native schedule the program is held here like at its other waits, until the vblank: sync_hold.)
		if (!m_world && !m_offroad)
		{
			if (!m_usa_wave_addr || m_ram0[m_framrate_addr] != 0 || m_ram0[m_usa_wave_addr] != 14 || m_ram0[m_usa_rmode_addr] != 2 ||
			    (m_ram0[0xC8F5] & 0xC0u) != 0xC0u || m_ram0[m_framrate_addr - 1] != 0) return 0;
			if (steady_cadence == 3 && m_sync_chunk > 0) { sync_hold(); m_cpu->skip_rest_of_slice(); }
			return 3;
		}
		if (!m_world || now_cycles() >= m_blit_free) return 0;
		// (only while the car drives out of the garage: race mode, neither countdown nor race running. See blit_account.)
		const uint32_t fa = world_flags_addr();
		return fa && m_ram0[fa - 1] == 4 && !(m_ram0[fa] & 0xcu) ? 3u : 0u;
	}
	case 0x980020: return uint32_t(m_vpos);         // scanline
	case 0x980040: return m_page_control;
	case 0x980083: dma_trigger(); return 0;
	case 0x990000: return 4;                        // INTCS
	case 0x991030: return m_world || m_offroad ? uint32_t((inputs.in1 & 0x7fff) | pic_status()) * 0x10001u : inputs.in1;
	case 0x991060:
	{
		uint16_t val = inputs.in0;
		// H-pattern shifter emulation: gear buttons become mutually exclusive positions
		static const uint16_t gearbits[5] = {0, in0bit::GEAR1, in0bit::GEAR2, in0bit::GEAR3, in0bit::GEAR4};
		val = (val | 0x3c00) ^ gearbits[std::min(std::max(inputs.gear, 0), 4)];
		return (uint32_t(val) << 16) | val;
	}
	// (The switches are on the upper half of the word: Cruis'n USA's start-up shifts it down by 16 into DIPRAM (CUSA.ASM),
	// Off Road Challenge reads them there too. Until 27 November 2026 the Cruis'n games got them in the lower half only:
	// Cruis'n USA then saw every switch as 0 - found when two linked cabinets both took themselves for the master.)
	case 0x992000: return inputs.dsw * 0x10001u;
	case 0x993000: return (m_control_data & 0x40) ? 0xffffffffu : (uint32_t(adc_read()) << m_adc_shift);
	case 0x995000: return uint32_t(m_wheel_board_output) << 8;
	case 0x996000: return m_world || m_offroad ? uint32_t(pic_read()) << 16 : 0;
	default:
		if (m_world && addr >= 0x9d0000 && addr < 0x9d2000)
		{
			const bool bit = (0x3017c636u >> (~m_world_bit_index & 31)) & 1;
			m_world_bit_index = (m_world_bit_index + 1) & 0x1ff;
			return bit ? m_nvram[addr - 0x9d0000] : ~m_nvram[addr - 0x9d0000];
		}
		return 0;
	case 0x997000:
	{
		if (link.active()) return link.data_r();
		uint16_t data = 0;
		uint16_t mask = 0;
		if (m_comm_flags & 0x20) mask |= (m_comm_data >> 4) & 0xf00;
		if (m_comm_flags & 0x40) mask |= 0xff;
		data = m_comm_data & mask;
		if (m_comm_flags & 0x20) data &= ~((m_comm_data >> 4) & 0xf00);
		if (m_comm_flags & 0x40) data &= ~0xff;
		return uint32_t(data) << 16;
	}
	}
}

void MidVUnit::io_write(offs_t addr, uint32_t data)
{
	if (addr >= 0x980020 && addr < 0x98002c)
	{
		video_control_write(int(addr - 0x980020), data);
		return;
	}
	switch (addr)
	{
	case 0x980040: page_control_write(data); break;
	case 0x993000:
		if (!(m_control_data & 0x20))
			adc_write(uint8_t(data >> m_adc_shift));
		break;
	case 0x994000:
		m_control_data = uint16_t(data);
		if (on_dcs_reset) on_dcs_reset((m_control_data >> (m_world || m_offroad ? 11 : 1)) & 1);
		break;
	case 0x9d0000: if (m_world) m_world_bit_index = 0; break;
	case 0x996000: if (m_world || m_offroad) pic_write(uint8_t(data >> 16)); break;
	case 0x995000: wheel_board_write(data); break;
	case 0x995020: m_cmos_protected = ((data & 0xc00) != 0xc00); break;
	case 0x997000: m_comm_data = uint16_t(data >> 16); if (link.active()) link.data_w(data); break;
	case 0x997001: m_comm_flags = uint8_t((data >> 24) & 0xe0); if (link.active()) link.flags_w(data); break;
	case 0x9a0000:
		if (on_sound_data) on_sound_data(uint8_t(data));
		break;
	default: break;
	}
}

// ---------------------------------------------------------------------------------------
// ADC0844
// ---------------------------------------------------------------------------------------

void MidVUnit::adc_write(uint8_t v)
{
	if (m_adc_intr) { m_adc_intr = false; m_cpu->set_input(3, CLEAR_LINE); }
	m_adc_channel = v & 0x0f;
	m_adc_event = now_cycles() + 1000;     // 40 us
}

uint8_t MidVUnit::adc_read()
{
	if (m_adc_intr) { m_adc_intr = false; m_cpu->set_input(3, CLEAR_LINE); }
	return m_adc_result;
}

void MidVUnit::adc_conversion_done()
{
	auto clamp = [](int v) { return uint8_t(std::min(255, std::max(0, v))); };
	int ch1 = inputs.wheel, ch2 = inputs.accel, ch3 = inputs.brake, ch4 = 0xff;
	switch (m_adc_channel)
	{
	case 0x00: case 0x08: m_adc_result = clamp(0xff - (ch2 - ch1)); break;
	case 0x01: case 0x09: m_adc_result = clamp(0xff - (ch1 - ch2)); break;
	case 0x02: case 0x0a: m_adc_result = clamp(0xff - (ch4 - ch3)); break;
	case 0x03: case 0x0b: m_adc_result = clamp(0xff - (ch3 - ch4)); break;
	case 0x04: m_adc_result = uint8_t(ch1); break;
	case 0x05: m_adc_result = uint8_t(ch2); break;
	case 0x06: m_adc_result = uint8_t(ch3); break;
	case 0x07: m_adc_result = uint8_t(ch4); break;
	case 0x0c: m_adc_result = clamp(0xff - (ch4 - ch1)); break;
	case 0x0d: m_adc_result = clamp(0xff - (ch4 - ch2)); break;
	case 0x0e: m_adc_result = clamp(0xff - (ch4 - ch3)); break;
	case 0x0f: m_adc_result = 0x00; break;
	}
	m_adc_intr = true;
	m_cpu->set_input(3, ASSERT_LINE);
}

// ---------------------------------------------------------------------------------------
// wheel board / Galil motion controller stub
// ---------------------------------------------------------------------------------------

void MidVUnit::galil_set_input(const char *s)
{
	m_galil_input = s;
	m_galil_input_index = 0;
	m_galil_input_length = uint8_t(std::strlen(s));
}

void MidVUnit::wheel_board_write(uint32_t data)
{
	if (BIT(data, 11) && !BIT(m_wheel_board_last, 11))
	{
		m_wheel_board_u8_latch = 0;
		m_wheel_board_u8_latch |= BIT(data, 0) << 6;
		m_wheel_board_u8_latch |= BIT(data, 1) << 5;
		m_wheel_board_u8_latch |= BIT(data, 2) << 4;
		m_wheel_board_u8_latch |= BIT(data, 3) << 3;
	}

	if (!BIT(data, 9))
	{
		// U13 74HC245 (DCS): ignored
	}
	else if (!BIT(data, 10))
	{
		uint8_t arg = data & 0xff;
		uint8_t wa = BIT(m_wheel_board_u8_latch, 6) | (BIT(m_wheel_board_u8_latch, 5) << 1) | (BIT(m_wheel_board_u8_latch, 4) << 2);
		if (BIT(m_wheel_board_u8_latch, 3))
		{
			switch (wa)
			{
			case 0:
				m_wheel_board_output = m_galil_input[m_galil_input_index++];
				break;
			case 1:
				if (arg != 0xd)
				{
					m_galil_output[m_galil_output_index] = char(arg);
					if (m_galil_output_index < 450)
						m_galil_output_index++;
				}
				else
				{
					// (A game frame per vblank, native_rate: the answer "no axis stopped" instead. PLMOTION of MOTION.ASM
					// asks every 30th frame of the player's process; on "V$00" G_STRING sets WAITTIK to 2, which lights
					// MOTION_SAFETY_ON until WAITTIK - NFRAMES is 0: within the same call at the cabinet's two vblanks a
					// frame, a frame later at one - and HUD.ASM showed "SAFETY MAT ACTIVATED" for that frame, a flash
					// twice a second, the user, 11 December 2026.)
					if (std::strstr(m_galil_output, "MG \"V\" IBO {$2.0}")) galil_set_input(m_nr_factor > 1 ? "V$06" : "V$00");
					else if (std::strstr(m_galil_output, "MG \"X\", _TSX {$2.0}")) galil_set_input("X$00");
					else if (std::strstr(m_galil_output, "MG \"Y\", _TSY {$2.0}")) galil_set_input("Y$00");
					else if (std::strstr(m_galil_output, "MG \"Z\", _TSZ {$2.0}")) galil_set_input("Z$00");
					else galil_set_input(":");
					std::memset(m_galil_output, 0, m_galil_output_index);
					m_galil_output_index = 0;
				}
				break;
			case 2:
				m_wheel_board_output = (m_galil_input_index < m_galil_input_length) ? 0x80 : 0x0;
				break;
			case 3: break;
			case 4:
				galil_set_input(":");
				m_galil_output_index = 0;
				std::memset(m_galil_output, 0, 450);
				break;
			}
		}
		else
		{
			switch (wa)
			{
			case 4:
				wheel_motor = arg;
				break;                                    // WHLCTLZ
			case 5: for (int b = 0; b < 8; b++) lamps[b] = BIT(data, b); break;  // DRVCTLZ
			default: break;
			}
		}
	}
	m_wheel_board_last = data;
}

// ---------------------------------------------------------------------------------------
// video
// ---------------------------------------------------------------------------------------

void MidVUnit::dma_queue_write(uint32_t data)
{
	if (m_dma_data_index < 16)
		m_dma_data[m_dma_data_index++] = uint16_t(data);
}

void MidVUnit::dma_trigger()
{
	struct TwT { MidVUnit &m; double t0; ~TwT() { if (m.m_tw_run) m.m_tw_ms_quad += perf_now_ms() - t0; } } twt{*this, m_tw_run ? perf_now_ms() : 0.0};
	VQuad q;
	std::memcpy(q.dma, m_dma_data, sizeof(q.dma));
	// World draws the neutral glyph through the same HUD path as three erroneous
	// 578-pixel green strips. Keep the 9-pixel glyph and place it in the gear box.
	if (m_world && q.dma[0] == 0x0900 && q.dma[1] == 0x0a00 &&
	    q.dma[3] == 0x0168 && q.dma[5] == 0x0168 &&
	    q.dma[7] == 0x0174 && q.dma[9] == 0x0174 &&
	    q.dma[2] >= 0x0101 && q.dma[4] >= 0x0101 &&
	    std::abs(int(q.dma[4]) - int(q.dma[2])) >= 500)
	{
		m_dma_data_index = 0;
		return;
	}
	if (m_world && q.dma[0] == 0x0900 && q.dma[1] == 0x0a00 &&
	    q.dma[3] == 0x0168 && q.dma[5] == 0x0168 &&
	    q.dma[7] == 0x0174 && q.dma[9] == 0x0174 &&
	    q.dma[10] == 0x00d7 && q.dma[11] == 0x00e0 &&
	    int(q.dma[4]) - int(q.dma[2]) == 9)
	{
		for (int i : {2, 4, 6, 8}) q.dma[i] = uint16_t(q.dma[i] + 203);
	}
	if (m_world && (blit_ns_per_pixel > 0 || blit_ns_per_polygon > 0)) blit_account(q);
	if (dbg_rects && ((q.dma[0] & 0x300) == 0x100 || dbg_rects_all))
	{
		int x0 = 32767, x1 = -32768, y0 = 32767, y1 = -32768;
		for (int i = 0; i < 4; i++) { const int x = int16_t(q.dma[2 + i * 2]), y = int16_t(q.dma[3 + i * 2]); x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
		if (x1 - x0 > 100 || dbg_rects_all)
			fprintf(stderr, "RECT f%llu pc=%06X x %d..%d y %d..%d flags=%04X pal=%04X tex=%04X uv %04X %04X %04X %04X v %d,%d %d,%d %d,%d %d,%d%c", (unsigned long long)m_frame_count, m_cpu->pc(), x0, x1, y0, y1,
			        q.dma[0], q.dma[1], q.dma[14], q.dma[10], q.dma[11], q.dma[12], q.dma[13],
			        int16_t(q.dma[2]), int16_t(q.dma[3]), int16_t(q.dma[4]), int16_t(q.dma[5]), int16_t(q.dma[6]), int16_t(q.dma[7]), int16_t(q.dma[8]), int16_t(q.dma[9]), 10);
	}
	if (m_world && clean_sky)
	{
		sky_cleanup(q);
		// All pictures of the sky panorama at once, not each when it first comes into view: an exported picture can span
		// two of them, and a texture pack knows it with both cleaned or with neither (see export_panorama).
		if (m_bd_lo && m_cpu->pc() >= m_bd_lo && m_cpu->pc() < m_bd_hi && (q.dma[0] & 0x300) == 0x100 && m_bd_step && m_bd_count && m_bd_base_addr && m_bd_base_addr < m_ram0.size())
		{
			const int base = int(m_ram0[m_bd_base_addr] & 0xffff), k = (int(q.dma[14]) - base) / int(m_bd_step);
			if (k >= 0 && k < int(m_bd_count) && base + k * int(m_bd_step) == int(q.dma[14]))
			{
				VQuad t = q;
				for (int j = 0; j < int(m_bd_count); j++) { t.dma[14] = uint16_t(base + j * int(m_bd_step)); if (j != k) sky_cleanup(t); }
				if (!texrepl.active() && m_gpu && m_bd_step == 256 && world_shown()) sky_join(base, q.dma[1]);   // (a pack has its own, levelled pictures: tools/texpack/sky_blend.py)
			}
		}
	}
	if (quad_stats) poly_stat(q);
	if (quad_dump)
	{
		fprintf(quad_dump, "%llu %llu %06X %d", (unsigned long long)m_frame_count, (unsigned long long)page_flips, m_cpu->pc(), int(writer_is_2d()));
		for (int r = 8; r <= 20; r++) fprintf(quad_dump, " %X", m_cpu->reg(r));
		for (int k = 0; k < 6; k++) fprintf(quad_dump, " %X", ram_peek(m_cpu->reg(20) - uint32_t(k)));
		for (int k = 0; k < 15; k++) fprintf(quad_dump, " %X", q.dma[k]);
		fprintf(quad_dump, " %X", m_offroad ? m_ram0[0x1120C] : 0u);
		// (what the word on top of the stack points at: Off Road Challenge's entry in its list of what to draw)
		for (int k = -3; k < 9; k++) fprintf(quad_dump, " %X", ram_peek(ram_peek(m_cpu->reg(20)) + uint32_t(k)));
		fprintf(quad_dump, " P%X V%d%c", unsigned(m_page_control), m_vpos, 10);
	}
	if (depth_stats && !writer_is_2d())
	{
		float z[4];
		depth_quads++;
		if (quad_z(q, z) && std::max(std::max(z[0], z[1]), std::max(z[2], z[3])) > 3.0f * std::min(std::min(z[0], z[1]), std::min(z[2], z[3]))) depth_odd++;
		if (quad_z(q, z)) { depth_hits++; m_depth_far_now = std::max(m_depth_far_now, std::min(std::min(z[0], z[1]), std::min(z[2], z[3]))); }
	}
	if (m_frame_count >= wide_log_from)
	{
		const bool bd = m_world && m_bd_lo && m_cpu->pc() >= m_bd_lo && m_cpu->pc() < m_bd_hi;
		if (bd) m_bd_frame = m_frame_count;
		int x0 = 32767, x1 = -32768, y0 = 32767, y1 = -32768;
		for (int i = 0; i < 4; i++) { const int x = int16_t(q.dma[2 + i * 2]), y = int16_t(q.dma[3 + i * 2]); x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
		const bool full = x0 <= 0 && x1 >= 511 && y0 <= 0 && y1 >= 399, big = x1 - x0 >= 400 && y1 - y0 >= 300;
		const bool d2 = writer_is_2d(), tex = (q.dma[0] & 0x300) == 0x100;
		m_wc.quads++; if (bd) m_wc.bd++;
		if (full) (tex ? m_wc.full_tex : m_wc.full_flat)++;
		if (d2) { m_wc.d2++; if (full) m_wc.d2_full++; if (big) m_wc.d2_big++; } else m_wc.d3++;
	}
	q.page = (m_page_control & 4) ? 1 : 0;
	// Cruis'n USA draws its sky (INFINITY in INFIN.ASM) as twelve pictures of 256 pixels side by side. Where the row of
	// points it is made from wraps round, one of them comes out with its left edge at the row's far end and its right edge
	// at the start: a picture stretched backwards over five others, 1,280 pixels wide. On the cabinet all of it lies beyond
	// the right edge of the screen (the next picture repairs the part inside); in the widescreen margin it was a grey smear
	// over the sky. With a margin such a sky picture is not drawn: what it covers has been drawn by the pictures before it.
	// (Cruis'n USA alone. Until 30 November 2026 Off Road Challenge went through this test too, and a polygon of a
	// mountain whose texture happens to have these corners was dropped whenever it was wider than 400 pixels - found
	// when the tween's twin, which had no renderer and so did not test, drew one polygon more than the game.)
	if ((m_gpu || m_is_twin) && m_wide && !m_world && !m_offroad && (q.dma[0] & 0x2f00) == 0x0100 && (q.dma[10] & 0xff) == 0 && q.dma[11] == 0 && q.dma[12] == 0x00ff && (q.dma[13] & 0xff) == 0xff)
	{
		int x0 = 32767, x1 = -32768;
		for (int i = 0; i < 4; i++) { const int x = int16_t(q.dma[2 + i * 2]); x0 = std::min(x0, x); x1 = std::max(x1, x); }
		if (x1 - x0 > 400) { m_dma_data_index = 0; return; }
	}
	if (m_gpu || m_is_twin)
	{
		const bool backdrop = m_world && m_bd_lo && m_cpu->pc() >= m_bd_lo && m_cpu->pc() < m_bd_hi;
		if (backdrop) m_bd_frame = m_frame_count;
		if (backdrop && texrepl.exporting()) export_panorama(q);
		if (backdrop && subpixel) world_backdrop_shift(q);
		if (subpixel && m_usa_bd_lo && m_cpu->pc() >= m_usa_bd_lo && m_cpu->pc() < m_usa_bd_hi) usa_backdrop_shift(q);
		if (subpixel && m_or_sky_lo) offroad_sky_shift(q);
		if (backdrop && m_wide && world_shown()) world_backdrop(q);
		else { m_bd_n = 0; gpu_add_quad(q); if (m_offroad) offroad_sky(q); }
		m_bd_dx = m_bd_dy = 0.0f;
		for (float &v : m_bd_corner) v = 0.0f;
		quads_last_frame++;
		m_dma_data_index = 0;
		return;
	}
	if (texrepl.active() && (q.dma[0] & 0x300) == 0x100 && (q.dma[0] & 0xc00) != 0x400)
	{   // texture export without a GPU (headless); with a pack loaded there: how many polygons it would replace (stat_hit / stat_miss)
		GpuQuad g{};
		g.texbase = q.dma[14];
		texrepl.lookup(q.dma, m_textureram.data(), m_palette_rgb.data(), m_tex_gen, texrepl.layers() > 0 ? &g : nullptr);
	}
	if (texrepl.exporting() && m_world && m_bd_lo && m_cpu->pc() >= m_bd_lo && m_cpu->pc() < m_bd_hi) export_panorama(q);
	if (!skip_raster)
	{
		if (m_raster) { RasterCmd c; c.kind = RasterCmd::Quad; c.q = q; m_raster->push(c); }
		else draw_quad(q);
	}
	quads_last_frame++;
	m_dma_data_index = 0;
}

// Cruis'n World loads the selection screens' sheet (race tiles, "choose transmission" and its two signs, the garage) into
// the top of the texture strip when the selection begins, and starts to load the chosen track's textures from the bottom
// of the strip as soon as the race is picked, in the background. The sets of Germany, England, France and Italy are so
// large that their end runs into the sheet: 185 vblanks after the pick, title and signs of the transmission screen showed
// pieces of the track (at any draw distance and clock; with the drawing time of the board counted in the menus as well it
// happens 200 to 300 vblanks later, still inside that screen's ten seconds - whether the board shows it is not known).
// While the selection is on (mode 3), a word of the strip that was already written since the selection began is therefore
// not overwritten: the second write is held back and done when the selection ends (the car leaves for the garage door,
// mode 4), before anything of the track is drawn. Returns true when the write was held.
bool MidVUnit::sel_hold(size_t o, uint32_t data)
{
	const uint32_t fa = world_flags_addr();
	const bool sel = fa && m_ram0[fa - 1] == 3;
	if (sel != m_sel_on)
	{
		if (sel) m_sel_written.assign(m_textureram.size() / 2, 0);
		else sel_release();
		m_sel_on = sel;
	}
	if (!sel) return false;
	uint8_t &w = m_sel_written[o >> 1];
	if (w) { m_sel_held.emplace_back(uint32_t(o), uint16_t(data)); return true; }
	w = 1;
	return false;
}

void MidVUnit::sel_release()
{
	raster_sync();
	if (m_sel_held.empty()) return;
	if (m_gpu && (!m_gseg.empty())) gpu_flush_quads();
	for (const auto &h : m_sel_held)
	{
		m_textureram[h.first] = uint8_t(h.second);
		m_textureram[h.first + 1] = uint8_t(h.second >> 8);
		const int row = int(h.first >> 8);
		m_tex_lo = std::min(m_tex_lo, row);
		m_tex_hi = std::max(m_tex_hi, row);
		texrepl.rows_written(row, row);
	}
	m_sel_held.clear();
	m_tex_gen++;
}

// The time the board needs to draw.
//
// The V-Unit's drawing hardware takes the polygons from a FIFO and plots them one after the other; FIFO_STATUS (980082h,
// VUNIT.EQU: bit 0 "FIFO is not empty", bit 1 "DMA is plotting an image") tells the program whether it is still at it.
// Cruis'n World's main loop waits for both bits before it asks for the page swap (2.4: 556B..5572), so a picture with a
// lot to draw takes longer than the CPU's own work. MAME answers "idle" always, and so did this program: every picture was
// drawn in no time. It shows where the game counts in pictures what it moves by time: the car leaves the garage of the car
// selection for a fixed number of pictures (2,000 polygons each, large ones), driving by the clock. On the board those
// pictures take three vblanks and the car is through the door and on the road when the garage is taken away; with pictures
// of two vblanks it has only come two thirds of the way, the garage's floor is gone and for 24 vblanks there is no ground
// under the camera (seen on every track).
// The model: a polygon takes its pixels inside the arcade's 512 x 400 picture times blit_ns_per_pixel, one after the
// other; the status is busy until the last one is done. Pixels in the widescreen margins cost nothing (the board has none).
// 50 ns is the smallest time with which the garage's pictures take three vblanks on every track (measured: 675,000 to
// 1,030,000 pixels per garage picture, 320,000 to 765,000 per race picture).
// The status is reported only during that drive (race mode before the countdown). With one time per pixel the heaviest
// race pictures (Hawaii, New York) would take three vblanks as well, 2 to 9 % of them; whether the board does that is not
// known, so races and menus keep the pace they had.
void MidVUnit::blit_account(const VQuad &q)
{
	float x[4], y[4];
	for (int i = 0; i < 4; i++)
	{
		x[i] = std::clamp(float(int16_t(q.dma[2 + i * 2])), 0.0f, 512.0f);
		y[i] = std::clamp(float(int16_t(q.dma[3 + i * 2])), 0.0f, 400.0f);
	}
	float twice = 0;
	for (int i = 0; i < 4; i++) { const int j = (i + 1) & 3; twice += x[i] * y[j] - x[j] * y[i]; }
	const double pixels = std::max(1.0, double(std::fabs(twice)) * 0.5);
	const uint64_t now = now_cycles();
	m_blit_free = std::max(m_blit_free, now) + uint64_t((pixels * blit_ns_per_pixel + blit_ns_per_polygon) * double(CPU_HZ) * 1e-9 + 0.5);
	dbg_blit_pixels += pixels; dbg_blit_polygons++;
}

// Cruis'n World draws what is behind the race as tiles: three 256 x 256 pictures of a six-picture panorama for the sky, placed
// by the heading, three for the sea or the ground below the horizon, and a plain box under them; with the camera rolled the
// row is turned. Three tiles are 766 pixels: enough for the arcade's 512 wherever the row starts, not for a wide picture, and
// what the row does not cover keeps the last picture drawn there (seen at the right edge in 21:9, Hawaii). The routine has
// no room for more (its tile positions and the picture table are five words from other data), so the row is continued here:
// after the third tile of a row, tiles are added before the first and after the third, each one step of the row further and
// with the panorama's previous / next picture, as long as they reach into the picture. The plain box is made longer.
// World's sky is a panorama of several pictures (six), of which the game draws the three in the direction the car looks.
// A track that never turns the car all the way round would leave some of them out of a texture export, and in widescreen
// the margins show exactly those: with a texture pack, parts of the sky stayed in the original resolution. The export
// therefore records every picture of the panorama whenever one of them is drawn.
// The sky clean-up (sky_cleanup) changes a picture's texels when a race view first shows it, and a pack's picture is chosen
// by its texels: a pack made from an export without the clean-up lost the sky as soon as the race began (HD in the garage,
// the original after it). The export is therefore run both ways, and the pack holds both states of every sky.
void MidVUnit::export_panorama(const VQuad &q)
{
	if ((q.dma[0] & 0x300) != 0x100 || !m_bd_step || !m_bd_count || !m_bd_base_addr || m_bd_base_addr >= m_ram0.size()) return;
	const int base = int(m_ram0[m_bd_base_addr] & 0xffff), k = (int(q.dma[14]) - base) / int(m_bd_step);
	if (k < 0 || k >= int(m_bd_count) || base + k * int(m_bd_step) != int(q.dma[14])) return;
	if (dbg_sky_log && base != m_sky_logged)
	{   // SKYLOG=1 (headless): where a track's sky panorama sits in the strip (tools/texpack/sky_seams.py)
		m_sky_logged = base;
		std::fprintf(stderr, "SKY base %d step %u count %u%c", base, m_bd_step, m_bd_count, 10);
	}
	VQuad t = q;
	for (int j = 0; j < int(m_bd_count); j++)
	{
		if (j == k) continue;
		t.dma[14] = uint16_t(base + j * int(m_bd_step));
		texrepl.lookup(t.dma, m_textureram.data(), m_palette_rgb.data(), m_tex_gen, nullptr);
	}
}

// Cruis'n World, subpixel: the sky between its whole pixels (the user, 29 November 2026, with the polygons' corners
// exact: "die Hintergruende bewegen sich jetzt etwas ruckelig, grosse Schritte statt feine Schritte").
// The backdrop is rows of three 256-pixel tiles. Where a row lies along itself comes from the heading: 2.4, 963D: the
// heading times 244.4375 is made a whole number (FIX R2,R2), its low eight bits are the row's shift - the sky turns
// by whole pixels of the 512, four or eight pixels of the picture at a time. A hook at that FIX keeps what it cuts
// off (m_bd_frac), and the tiles are moved by it along the row (the row's direction is the camera's roll: D546, -D545).
// Across the row - the camera's pitch and roll - the game computes the tiles' corners as floats and keeps them in a
// list before it rounds them (9717: STF R7,*AR1++ / FIX / STI, the list's end in D53E): the first corner's own
// fraction is taken from there for the whole tile. (All of a tile by one amount: with the camera rolled each corner
// has a fraction of its own, up to half a pixel that is not followed.) A corner the game puts on a whole number lies
// on it, not in the pixel's middle.
void MidVUnit::world_backdrop_shift(const VQuad &q)
{
	m_bd_dx = m_bd_dy = 0.0f;
	if (m_bd_fix_pc == ~0u || (q.dma[0] & 0x300) != 0x100) return;   // (the tiles; the plain boxes reach beyond the picture anyway)
	float cs = 1.0f, sn = 0.0f;
	if (m_bd_cos_addr && m_bd_sin_addr)
	{
		cs = float(c3x_to_double(m_ram0[m_bd_cos_addr])); sn = float(c3x_to_double(m_ram0[m_bd_sin_addr]));
		if (!(std::fabs(cs) <= 1.01f) || !(std::fabs(sn) <= 1.01f) || std::fabs(cs * cs + sn * sn - 1.0f) > 0.05f) { cs = 1.0f; sn = 0.0f; }
	}
	float bx = -0.5f, by = -0.5f;
	if (m_bd_ptr_addr)
	{
		const uint32_t end = m_ram0[m_bd_ptr_addr];
		const float x0 = float(c3x_to_double(ram_peek(end - 8))), y0 = float(c3x_to_double(ram_peek(end - 7))), x2 = float(c3x_to_double(ram_peek(end - 4))), y2 = float(c3x_to_double(ram_peek(end - 3)));
		if (std::floor(x0) == float(int16_t(q.dma[2])) && std::floor(y0) == float(int16_t(q.dma[3])) && std::floor(x2) == float(int16_t(q.dma[6])) && std::floor(y2) == float(int16_t(q.dma[7])))
		{ bx = x0 - std::floor(x0) - 0.5f; by = y0 - std::floor(y0) - 0.5f; }
	}
	// (the row moves against the number: a larger shift lies farther left - measured, the tiles' places from frame to
	// frame are even with the fraction taken off and jump back and forth with it added)
	m_bd_dx = bx - m_bd_frac * cs;
	m_bd_dy = by + m_bd_frac * sn;
}

// Cruis'n USA, the same (4.5: the backdrop's routine at 8280..8470). Its three senders - the sky's tiles, plain boxes,
// the ground's tiles - take a quad's corners from twelve floats at AR6 (x, y, z of four points: +0, +3, +9, +6) and
// round them down as they send them, so each corner's own fraction is there to be read (the first corner that is
// not on the picture's bottom edge speaks for the quad). What is not there is the heading's: 840A makes the heading
// times a factor a whole number before any of it is computed (FIX R2,R2, the hook; m_bd_frac), and the quad is moved
// by it along its own top edge.
void MidVUnit::usa_backdrop_shift(const VQuad &q)
{
	m_bd_dx = m_bd_dy = 0.0f;
	for (float &c : m_bd_corner) c = 0.0f;
	const uint32_t block = m_cpu->reg(14);
	// (AR6 is one column of points on when the quad is sent: this quad's four are the two before it and the two at it)
	static const int at[4] = {-6, -3, 3, 0};
	float fx[4], fy[4];
	for (int v = 0; v < 4; v++)
	{
		fx[v] = float(c3x_to_double(ram_peek(block + uint32_t(at[v])))); fy[v] = float(c3x_to_double(ram_peek(block + uint32_t(at[v]) + 1)));
		if (!(std::fabs(fx[v]) < 30000.0f) || !(std::fabs(fy[v]) < 30000.0f)) return;
	}
	// (along the row: the edge from the first corner on which the picture's columns run - towards the larger column)
	const int along = (q.dma[11] & 0xff) != (q.dma[10] & 0xff) ? 1 : 3;
	const float turn = (q.dma[10 + along] & 0xff) > (q.dma[10] & 0xff) ? 1.0f : -1.0f;
	const float ex = turn * (fx[along] - fx[0]), ey = turn * (fy[along] - fy[0]), len = std::sqrt(ex * ex + ey * ey);
	if (len < 8.0f) return;
	// Every corner where its own float has it (m_bd_corner). At first the whole quad was moved by one corner's
	// fraction: with the camera rolled - any bend - the corners' fractions differ, two quads no longer met in the
	// corner they share, and the line where the sky's tiles meet each other and the sea flickered (the user,
	// 29 November 2026: "in usa flackert er an der Verbindungslinie und bewegt nicht sauber"). A corner two quads
	// share is the same float for both. A corner the game holds on the picture's bottom edge stays there.
	bool all = true;
	for (int v = 0; v < 4 && all; v++)
	{
		const int y = int16_t(q.dma[3 + v * 2]);
		all = std::floor(fx[v]) == float(int16_t(q.dma[2 + v * 2])) && (y >= 400 || std::floor(fy[v]) == float(y));
	}
	if (all)
	{
		for (int v = 0; v < 4; v++)
		{
			m_bd_corner[v * 2] = fx[v] - std::floor(fx[v]) - 0.5f + m_bd_frac * ex / len;
			m_bd_corner[v * 2 + 1] = int16_t(q.dma[3 + v * 2]) >= 400 ? 0.0f : fy[v] - std::floor(fy[v]) - 0.5f + m_bd_frac * ey / len;
		}
		return;
	}
	// (a quad whose corners are not these floats: all of it by the first corner's fraction, as before)
	int v = 0;
	while (v < 3 && int16_t(q.dma[3 + v * 2]) >= 400) v++;
	m_bd_dx = fx[v] - std::floor(fx[v]) - 0.5f + m_bd_frac * ex / len;
	m_bd_dy = fy[v] - std::floor(fy[v]) - 0.5f + m_bd_frac * ey / len;
}

void MidVUnit::world_backdrop(VQuad q)
{
	const float wide = float(m_wide);
	auto vx = [](const VQuad &v, int i) { return float(int16_t(v.dma[2 + i * 2])); };
	auto vy = [](const VQuad &v, int i) { return float(int16_t(v.dma[3 + i * 2])); };
	if ((q.dma[0] & 0x300) != 0x100)
	{
		// the box: longer by the margin at both ends of its long side
		m_bd_n = 0;
		const float ax = vx(q, 1) - vx(q, 0), ay = vy(q, 1) - vy(q, 0), bx = vx(q, 2) - vx(q, 1), by = vy(q, 2) - vy(q, 1);
		const bool first = ax * ax + ay * ay >= bx * bx + by * by;   // the long side is 0 -> 1 (and 3 -> 2), else 1 -> 2 (and 0 -> 3)
		const float lx = first ? ax : bx, ly = first ? ay : by, len = std::sqrt(lx * lx + ly * ly);
		if (len > 400.0f)
		{
			const float ux = lx / len * (wide + 8.0f), uy = ly / len * (wide + 8.0f);
			static const int near_first[4] = {0, 3, 1, 2}, near_second[4] = {1, 0, 2, 3};   // two vertices at the side's start, two at its end
			const int *o = first ? near_first : near_second;
			for (int k = 0; k < 4; k++)
			{
				const float sgn = k < 2 ? -1.0f : 1.0f;
				q.dma[2 + o[k] * 2] = uint16_t(int16_t(std::clamp(vx(q, o[k]) + sgn * ux, -32000.0f, 32000.0f)));
				q.dma[3 + o[k] * 2] = uint16_t(int16_t(std::clamp(vy(q, o[k]) + sgn * uy, -32000.0f, 32000.0f)));
			}
		}
		gpu_add_quad(q);
		return;
	}
	gpu_add_quad(q);
	m_bd_run[m_bd_n++] = q;
	if (m_bd_n < 3) return;
	m_bd_n = 0;
	const VQuad &a = m_bd_run[0], &b = m_bd_run[1], &c = m_bd_run[2];
	float sx[4], sy[4];
	for (int i = 0; i < 4; i++)
	{
		sx[i] = vx(b, i) - vx(a, i); sy[i] = vy(b, i) - vy(a, i);
		if (std::fabs(vx(c, i) - vx(b, i) - sx[i]) > 3.0f || std::fabs(vy(c, i) - vy(b, i) - sy[i]) > 3.0f) return;   // not a row
	}
	if (sx[0] * sx[0] + sy[0] * sy[0] < 100.0f * 100.0f) return;
	// the panorama's pictures: texture pages base, base + step, ... (count of them); a row of one picture repeats it
	const bool panorama = a.dma[14] != b.dma[14] && m_bd_step && m_bd_count && m_bd_base_addr < m_ram0.size();
	const int base = panorama ? int(m_ram0[m_bd_base_addr] & 0xffff) : 0;
	auto picture = [&](uint16_t tex, int by) -> uint16_t {
		if (!panorama) return tex;
		const int k = (int(tex) - base) / int(m_bd_step);
		if (k < 0 || k >= int(m_bd_count) || base + k * int(m_bd_step) != int(tex)) return tex;
		return uint16_t(base + ((k + by) % int(m_bd_count) + int(m_bd_count)) % int(m_bd_count) * int(m_bd_step));
	};
	// Below the row: on tracks without a sea (Japan) the sky ends at y = 166 and nothing but the landscape covers the
	// rest. In the arcade's picture the landscape is always there; in the margins it is not everywhere, and what is not
	// drawn keeps an old picture (smears at the horizon). Every tile of an upright row gets a strip below it down to the
	// picture's bottom edge, drawn here, behind everything that follows: in the colour of the tile's last texel row. (Not
	// that row itself stretched downwards, as it was at first: its texels differ from column to column, which gave a
	// band of vertical stripes wherever the landscape ends in the margin - 7 October.) A plain box per tile.
	auto below = [&](const VQuad &t) {
		int top = 32767, bottom = -32768;
		for (int i = 0; i < 4; i++) { const int y = int16_t(t.dma[3 + i * 2]); top = std::min(top, y); bottom = std::max(bottom, y); }
		if (bottom >= 399 || bottom - top < 100) return;
		int vlast = 0;
		for (int i = 0; i < 4; i++) { const int y = int16_t(t.dma[3 + i * 2]); if (y != top && y != bottom) return; if (y == bottom) vlast = t.dma[10 + i] >> 8; }
		int xl = 0, xr = 0, ul = -1, ur = -1;
		for (int i = 0; i < 4; i++)
			if (int16_t(t.dma[3 + i * 2]) == bottom)
			{
				const int x = int16_t(t.dma[2 + i * 2]), u = t.dma[10 + i] & 0xff;
				if (ul < 0 || u < ul) { ul = u; xl = x; }
				if (ur < 0 || u > ur) { ur = u; xr = x; }
			}
		if (ur - ul < 128) return;
		// one colour for the whole row of tiles, whatever part of the panorama is in view: the palette colour nearest to the
		// mean of that texel row over all of the panorama's pictures
		const uint32_t pix = t.dma[1];
		int pics[16], np = 0;
		if (panorama) for (int j = 0; j < int(m_bd_count) && np < 16; j++) pics[np++] = base + j * int(m_bd_step);
		else pics[np++] = t.dma[14];
		long sum[3] = {0, 0, 0}, n = 0;
		for (int j = 0; j < np; j++)
		{
			const size_t row = size_t(pics[j]) * 256 + size_t(vlast & 255) * 256;
			if (row + 256 > m_textureram.size()) return;
			for (int u = 0; u < 256; u++)
			{
				const uint32_t c = m_palette_rgb[(pix + m_textureram[row + size_t(u)]) & 0x7fffu];
				sum[0] += long(c & 0xff); sum[1] += long((c >> 8) & 0xff); sum[2] += long((c >> 16) & 0xff); n++;
			}
		}
		int best = 0; long bestd = 1L << 30;
		for (int j = 0; j < np; j++)
		{
			const size_t row = size_t(pics[j]) * 256 + size_t(vlast & 255) * 256;
			for (int u = 0; u < 256; u++)
			{
				const uint32_t c = m_palette_rgb[(pix + m_textureram[row + size_t(u)]) & 0x7fffu];
				const long d = std::labs(long(c & 0xff) * n - sum[0]) + std::labs(long((c >> 8) & 0xff) * n - sum[1]) + std::labs(long((c >> 16) & 0xff) * n - sum[2]);
				if (d < bestd) { bestd = d; best = m_textureram[row + size_t(u)]; }
			}
		}
		VQuad s = t;
		s.dma[0] = uint16_t((t.dma[0] & 0xf000) | uint16_t(best));   // a plain box in that colour
		// ...or, once it is known, in the colour of the ground beside the road (8 October): what is missing in the margins
		// below the horizon is ground - the track's terrain is a strip along the road, and the wide picture sees past its
		// side - and a band of sky haze there cut the sky off above the fields with a straight line.
		if (m_gnd_valid) { s.dma[0] = uint16_t((t.dma[0] & 0xf000) | m_gnd.idx); s.dma[1] = m_gnd.pix; }
		const int bx[4] = {xl, xr, xr, xl}, by[4] = {bottom, bottom, 400, 400};
		for (int i = 0; i < 4; i++) { s.dma[2 + i * 2] = uint16_t(int16_t(bx[i])); s.dma[3 + i * 2] = uint16_t(int16_t(by[i])); }
		gpu_add_quad(s);
		// ...and over that colour the ground's own texture, where it is large enough to show one: rows of pictures of it
		// that grow towards the viewer (each row 1.5 times the one above, as ground does in perspective), every second one
		// mirrored so that they join. It stands still - it is a backdrop, like the sky - but it is the same grass or
		// field as beside it instead of one colour.
		if (m_gnd_valid && m_gnd.u1 - m_gnd.u0 >= 24 && m_gnd.v1 - m_gnd.v0 >= 24)
		{
			m_gnd_fill = true;
			VQuad g = t;
			g.dma[0] = 0x0100; g.dma[1] = m_gnd.pix; g.dma[14] = m_gnd.tex;
			float y = float(bottom), h = 5.0f;
			for (int row = 0; y < 400.0f && row < 16; row++, y += h, h *= 1.5f)
			{
				const int w = std::max(8, int(h * 3.0f)), y0 = int(y), y1 = std::min(400, int(y + h) + 1);
				const int va = (row & 1) ? m_gnd.v1 : m_gnd.v0, vb = (row & 1) ? m_gnd.v0 : m_gnd.v1;
				for (int col = int(std::floor(float(xl) / float(w))); col * w < xr; col++)
				{
					const int x0 = col * w, x1 = x0 + w;
					const int ua = (col & 1) ? m_gnd.u1 : m_gnd.u0, ub = (col & 1) ? m_gnd.u0 : m_gnd.u1;
					const int qx[4] = {x0, x1, x1, x0}, qy[4] = {y0, y0, y1, y1}, qu[4] = {ua, ub, ub, ua}, qv[4] = {va, va, vb, vb};
					for (int i = 0; i < 4; i++)
					{
						g.dma[2 + i * 2] = uint16_t(int16_t(qx[i])); g.dma[3 + i * 2] = uint16_t(int16_t(qy[i]));
						g.dma[10 + i] = uint16_t(qu[i] | (qv[i] << 8));
					}
					gpu_add_quad(g);
				}
			}
			m_gnd_fill = false;
		}
	};
	below(a); below(b); below(c);
	for (int side = -1; side <= 1; side += 2)
	{
		VQuad e = side < 0 ? a : c;
		for (int k = 1; k <= 3; k++)
		{
			float x0 = 1e9f, x1 = -1e9f;
			for (int i = 0; i < 4; i++)
			{
				const float x = vx(e, i) + float(side) * sx[i], y = vy(e, i) + float(side) * sy[i];
				e.dma[2 + i * 2] = uint16_t(int16_t(std::clamp(x, -32000.0f, 32000.0f)));
				e.dma[3 + i * 2] = uint16_t(int16_t(std::clamp(y, -32000.0f, 32000.0f)));
				x0 = std::min(x0, x); x1 = std::max(x1, x);
			}
			if (x1 < -wide || x0 > 511.0f + wide) break;   // outside the picture: so are the ones after it
			e.dma[14] = picture(e.dma[14], side);
			if (clean_sky) sky_cleanup(e);   // (a picture the game itself has not drawn yet)
			gpu_add_quad(e);
			below(e);
		}
	}
}

// Cruis'n World's sky is a row of 256 x 256 pictures drawn as plain rectangles behind the race. The pictures in the ROM have
// a few wrong texels: single dark blue dots in the clouds and in the light sky (Hawaii: 4 on screen at the start; palette
// indices 12h and 15h among D0h..E0h). The loader copies the ROM words as they are and the dots are in different byte
// lanes, so it is the artwork, on the cabinet as well. When such a rectangle is drawn, its page is searched once for texels
// that are clearly darker than every one of their eight neighbours; each takes the index of its left neighbour. Stars
// (brighter than their surroundings) and everything with a similar neighbour stay. Race views only: menu pictures are
// dithered photographs, full of single dark texels that belong there.
// The sky panorama does not fit together in the artwork: at two of its six joints a cloud simply ends (two photographs
// side by side). On the cabinet a joint crosses the picture now and then; in the wide picture one is nearly always in
// view, a vertical line through the clouds. With the sky clean-up on (and no texture pack: a pack is chosen by the texels,
// and its pictures are levelled by tools/texpack/sky_blend.py) the joints are levelled in the texels: per joint and row
// the difference between the two edges (the mean of four columns each, smoothed along the joint) is taken out of both
// sides, half each, fading to nothing 48 texels in; every texel takes the colour of the sky's palette that is nearest.
// Done again when the textures change (another track), not while the palette is faded.
void MidVUnit::sky_join(int base, uint32_t pix)
{
	constexpr int W = 48, N = 6;
	if (m_join_gen == m_tex_gen || m_bd_count != N) return;
	const size_t first = size_t(base) * 256;
	if (first + size_t(N) * 0x10000 > m_textureram.size()) return;
	uint8_t *t = m_textureram.data() + first;
	auto band_sum = [&]() {
		uint64_t s = pix;
		for (int j = 0; j < N; j++)
			for (int y = 0; y < 256; y++)
				for (int x = 0; x < 2 * W; x++) s = s * 31 + t[size_t(j) * 0x10000 + size_t(y) * 256 + size_t(x < W ? x : 256 - 2 * W + x)];
		return s;
	};
	if (band_sum() == m_join_sum) { m_join_gen = m_tex_gen; return; }
	// the palette's colours that the sky uses
	bool used[256] = {};
	for (size_t k = 0; k < size_t(N) * 0x10000; k++) used[t[k]] = true;
	int rgb[256][3], top = 0;
	for (int i = 0; i < 256; i++)
	{
		const uint32_t c = m_palette_rgb[(pix + uint32_t(i)) & 0x7fffu];
		rgb[i][0] = int((c >> 16) & 0xff); rgb[i][1] = int((c >> 8) & 0xff); rgb[i][2] = int(c & 0xff);
		if (used[i]) top = std::max(top, std::max(rgb[i][0], std::max(rgb[i][1], rgb[i][2])));
	}
	if (top < 200) return;   // faded: later
	std::vector<uint8_t> src(t, t + size_t(N) * 0x10000);
	for (int j = 0; j < N; j++)
	{
		const uint8_t *L = &src[size_t(j) * 0x10000], *R = &src[size_t((j + 1) % N) * 0x10000];
		uint8_t *lo = t + size_t(j) * 0x10000, *ro = t + size_t((j + 1) % N) * 0x10000;
		std::vector<float> d(256 * 3);
		for (int y = 0; y < 256; y++)
			for (int c = 0; c < 3; c++)
			{
				float a = 0, b = 0;
				for (int x = 0; x < 4; x++) { a += float(rgb[L[y * 256 + 252 + x]][c]); b += float(rgb[R[y * 256 + x]][c]); }
				d[size_t(y) * 3 + c] = (b - a) * 0.25f;
			}
		for (int y = 0; y < 256; y++)
		{
			float s[3] = {0, 0, 0}; int n = 0;
			for (int yy = std::max(0, y - 2); yy <= std::min(255, y + 2); yy++, n++) for (int c = 0; c < 3; c++) s[c] += d[size_t(yy) * 3 + c];
			for (int x = 0; x < W; x++)
			{
				const float w = 0.5f * (1.0f - (float(x) + 0.5f) / float(W));
				for (int side = 0; side < 2; side++)
				{
					const int col = side == 0 ? 255 - x : x;
					const uint8_t old = (side == 0 ? L : R)[y * 256 + col];
					float want[3];
					for (int c = 0; c < 3; c++) want[c] = float(rgb[old][c]) + (side == 0 ? 1.0f : -1.0f) * s[c] / float(n) * w;
					int best = old; float bestd = 1e9f;
					for (int i = 0; i < 256; i++)
					{
						if (!used[i]) continue;
						const float e0 = float(rgb[i][0]) - want[0], e1 = float(rgb[i][1]) - want[1], e2 = float(rgb[i][2]) - want[2];
						const float e = e0 * e0 + e1 * e1 + e2 * e2;
						if (e < bestd) { bestd = e; best = i; }
					}
					(side == 0 ? lo : ro)[y * 256 + col] = uint8_t(best);
				}
			}
		}
	}
	if (!m_gseg.empty()) gpu_flush_quads();
	m_tex_lo = std::min(m_tex_lo, base);
	m_tex_hi = std::max(m_tex_hi, base + N * 256 - 1);
	m_tex_gen++;
	texrepl.rows_written(base, base + N * 256 - 1);
	m_join_gen = m_tex_gen;
	m_join_sum = band_sum();
}

void MidVUnit::sky_cleanup(const VQuad &q)
{
	raster_sync();
	const uint16_t *d = q.dma;
	if ((d[0] & 0x300) != 0x100 || (d[0] & 0x2c00) != 0 || !world_shown()) return;   // textured, opaque, not dithered
	int minx = 32767, maxx = -32768, miny = 32767, maxy = -32768, minu = 255, maxu = 0, minv = 255, maxv = 0;
	for (int i = 0; i < 4; i++)
	{
		const int x = int16_t(d[2 + i * 2]), y = int16_t(d[3 + i * 2]), u = d[10 + i] & 0xff, v = d[10 + i] >> 8;
		minx = std::min(minx, x); maxx = std::max(maxx, x); miny = std::min(miny, y); maxy = std::max(maxy, y);
		minu = std::min(minu, u); maxu = std::max(maxu, u); minv = std::min(minv, v); maxv = std::max(maxv, v);
	}
	if (maxx - minx < 200 || maxy - miny < 200 || maxu - minu < 250 || maxv - minv < 250) return;
	for (int i = 0; i < 4; i++)   // a rectangle parallel to the screen
	{
		const int x = int16_t(d[2 + i * 2]), y = int16_t(d[3 + i * 2]);
		if ((x != minx && x != maxx) || (y != miny && y != maxy)) return;
	}
	const uint32_t page = (uint32_t(d[14]) * 256) & 0x3fffff;
	if (size_t(page) + 0x10000 > m_textureram.size()) return;
	uint8_t *t = m_textureram.data() + page;
	auto sum = [&]() { uint64_t s = 0, w; for (size_t k = 0; k < 0x10000; k += 8) { std::memcpy(&w, t + k, 8); s = s * 31 + w; } return s; };
	const auto known = m_sky_sum.find(page);
	const uint64_t now = sum();
	if (known != m_sky_sum.end() && known->second == now) return;

	int lum[256];
	for (int i = 0; i < 256; i++) { const uint32_t c = m_palette_rgb[(d[1] + i) & 0x7fff]; lum[i] = int((c >> 16) & 0xff) + int((c >> 8) & 0xff) + int(c & 0xff); }
	std::vector<uint8_t> src(t, t + 0x10000);
	uint32_t n = 0;
	for (int y = 1; y < 255; y++)
		for (int x = 1; x < 255; x++)
		{
			const uint8_t *p = &src[size_t(y) * 256 + x];
			const int l = lum[*p] + 100;
			if (lum[p[-1]] > l && lum[p[1]] > l && lum[p[-256]] > l && lum[p[256]] > l && lum[p[-257]] > l && lum[p[-255]] > l && lum[p[255]] > l && lum[p[257]] > l)
			{
				t[size_t(y) * 256 + x] = p[-1];
				n++;
			}
		}
	if (n)
	{
		sky_texels_cleaned += n;
		if (m_gpu)
		{
			if (!m_gseg.empty()) gpu_flush_quads();
			m_tex_lo = std::min(m_tex_lo, int(page >> 8));
			m_tex_hi = std::max(m_tex_hi, int((page + 0xffff) >> 8));
		}
		m_tex_gen++;
		texrepl.rows_written(int(page >> 8), int((page + 0xffff) >> 8));
	}
	m_sky_sum[page] = n ? sum() : now;
}

// ---- polygon statistics (diagnostics, see midvunit.h) ----------------------------------------------------------------------
void MidVUnit::poly_stat(const VQuad &q)
{
	const uint16_t *d = q.dma;
	if ((d[0] & 0x2000) && m_shadow_mode != 0 && !writer_is_2d()) return;   // shadows go their own way (mask) or are not drawn
	const int wm = m_wide ? m_wide : rom_patches.wide_margin;
	const double W = double(512 + 2 * wm);
	double vx[4], vy[4], px[4], py[4];
	for (int i = 0; i < 4; i++) { vx[i] = double(int16_t(d[2 + i * 2])); vy[i] = double(int16_t(d[3 + i * 2])); px[i] = vx[i] + 0.5; py[i] = vy[i] + 0.5; }
	// the same nudge of "right" and "bottom" points as gpu_add_quad
	uint8_t rmask = 0, bmask = 0, eqmask = 0;
	for (int vn = 0; vn < 4; vn++)
	{
		const int nx = (vn + 1) & 3;
		if (vy[nx] == vy[vn] && vx[nx] == vx[vn]) eqmask |= 1 << vn;
		if (vy[nx] > vy[vn] || (vy[nx] == vy[vn] && vx[nx] < vx[vn])) rmask |= 1 << vn;
		if (vx[nx] < vx[vn] || (vx[nx] == vx[vn] && vy[nx] < vy[vn])) bmask |= 1 << vn;
	}
	if (eqmask != 0x0f)
		for (int vn = 0; vn < 4; vn++)
		{
			int eff = vn;
			while (eqmask & (1 << eff)) eff = (eff + 1) & 3;
			if (rmask & (1 << eff)) px[vn] += 0.001;
			if (bmask & (1 << eff)) py[vn] += 0.001;
		}
	const double minx = std::min(std::min(vx[0], vx[1]), std::min(vx[2], vx[3])), maxx = std::max(std::max(vx[0], vx[1]), std::max(vx[2], vx[3]));
	const double miny = std::min(std::min(vy[0], vy[1]), std::min(vy[2], vy[3])), maxy = std::max(std::max(vy[0], vy[1]), std::max(vy[2], vy[3]));
	const bool flat = (d[0] & 0x300) != 0x100 || (d[0] & 0xc00) == 0x400;
	const bool full = wm && flat && minx <= 0 && maxx >= 511 && miny <= 0 && maxy >= 399;   // the per-frame clear, stretched over the page
	for (int i = 0; i < 4; i++) px[i] = full ? (vx[i] <= 0 ? 0.5 : px[i] + 2.0 * wm) : px[i] + wm;

	// shape, from the distinct corners in drawing order
	int shape = ShapeDegenerate;
	{
		double cx[4], cy[4]; int n = 0;
		for (int i = 0; i < 4; i++)
		{
			bool dup = false;
			for (int k = 0; k < n; k++) dup |= cx[k] == vx[i] && cy[k] == vy[i];
			if (!dup) { cx[n] = vx[i]; cy[n] = vy[i]; n++; }
		}
		auto cross = [&](int a, int b, int c) { return (cx[b] - cx[a]) * (cy[c] - cy[a]) - (cy[b] - cy[a]) * (cx[c] - cx[a]); };
		if (n == 3) shape = cross(0, 1, 2) != 0 ? ShapeTriangle : ShapeDegenerate;
		else if (n == 4)
		{
			auto straddle = [&](int a, int b, int c, int e) { return cross(a, b, c) * cross(a, b, e) < 0 && cross(c, e, a) * cross(c, e, b) < 0; };
			double area2 = 0;
			for (int i = 0; i < 4; i++) { const int j = (i + 1) & 3; area2 += cx[i] * cy[j] - cx[j] * cy[i]; }
			if (straddle(0, 1, 2, 3) || straddle(1, 2, 3, 0)) shape = ShapeBowtie;
			else if (area2 == 0) shape = ShapeDegenerate;
			else
			{
				int pos = 0, neg = 0, zero = 0;
				for (int i = 0; i < 4; i++) { const double c = cross(i, (i + 1) & 3, (i + 2) & 3); pos += c > 0; neg += c < 0; zero += c == 0; }
				if (pos && neg) shape = ShapeConcave;
				else if (zero) shape = ShapeTriangle;                      // a corner on the line between its neighbours
				else shape = std::fabs(area2) * 0.5 == (maxx - minx) * (maxy - miny) ? ShapeRect : ShapeConvex;
			}
		}
	}

	// the shader's scan(): the two boundary edges at height y
	const double ymin = std::min(std::min(py[0], py[1]), std::min(py[2], py[3])), ymax = std::max(std::max(py[0], py[1]), std::max(py[2], py[3]));
	auto scan = [&](double y, double &xl, double &xr) {
		xl = 1e9; xr = -1e9;
		int cnt = 0;
		for (int i = 0; i < 4; i++)
		{
			const int j = (i + 1) & 3;
			const double ya = py[i], yb = py[j];
			if ((ya <= y && y < yb) || (yb <= y && y < ya))
			{
				const double x = px[i] + (px[j] - px[i]) * (y - ya) / (yb - ya);
				xl = std::min(xl, x); xr = std::max(xr, x);
				cnt++;
			}
		}
		return cnt >= 2;
	};
	const double bx0 = std::min(std::min(px[0], px[1]), std::min(px[2], px[3])), bx1 = std::max(std::max(px[0], px[1]), std::max(px[2], px[3]));
	poly_cur.quads++; poly_cur.shape[shape]++;
	for (int si = 0; si < kStatScales; si++)
	{
		const int s = kStatScale[si];
		const bool dil = s > 1;
		const double grow = dil ? 1.0 : 0.0;
		const double lx = std::clamp(std::floor(bx0 - grow), 0.0, W), hx = std::clamp(std::ceil(bx1 + grow), 0.0, W);
		const double ly = std::clamp(std::floor(ymin - grow), 0.0, 512.0), hy = std::clamp(std::ceil(ymax + grow), 0.0, 512.0);
		if (hx <= lx || hy <= ly) continue;
		const double box = (hx - lx) * (hy - ly) * double(s) * double(s);
		double cover = 0;
		const int r0 = int(ly) * s, r1 = int(hy) * s;
		for (int r = r0; r < r1; r++)
		{
			const double y = std::clamp((double(r) + 0.5) / double(s), 0.5, 511.5);
			double xl, xr;
			if (dil)
			{
				if (y < ymin - 0.5 || y >= ymax + 0.5) continue;
				if (!scan(std::clamp(y, ymin, ymax - 1e-3), xl, xr)) continue;
				xl -= 0.5; xr += 0.5;
			}
			else if (!scan(y, xl, xr)) continue;
			// pixel centres (i + 0.5) / s in [xl, xr), inside the rectangle
			const double a = std::max(std::ceil(xl * s - 0.5), lx * s), b = std::min(std::ceil(xr * s - 0.5), hx * s);
			if (b > a) cover += b - a;
		}
		poly_cur.box[si] += box; poly_cur.cover[si] += cover;
		if (si == 0) { poly_cur.shape_box[shape] += box; poly_cur.shape_cover[shape] += cover; }
	}
}

void MidVUnit::poly_frame_end()
{
	const uint32_t mode = m_ram0[0xC8F5];
	if (poly_cur.quads)
	{
		if (poly_log)
		{
			if (!poly_race_frames && ftell(poly_log) == 0)
			{
				fprintf(poly_log, "picture,mode,polygons,rect,triangle,convex,concave,bowtie,degenerate");
				for (int si = 0; si < kStatScales; si++) fprintf(poly_log, ",box_%dx,poly_%dx", kStatScale[si], kStatScale[si]);
				fprintf(poly_log, ",discarded_6x,efficiency_6x%c", 10);
			}
			fprintf(poly_log, "%llu,%X,%u", (unsigned long long)page_flips, mode, poly_cur.quads);
			for (int k = 0; k < kShapes; k++) fprintf(poly_log, ",%u", poly_cur.shape[k]);
			for (int si = 0; si < kStatScales; si++) fprintf(poly_log, ",%.0f,%.0f", poly_cur.box[si], poly_cur.cover[si]);
			fprintf(poly_log, ",%.0f,%.4f%c", poly_cur.box[5] - poly_cur.cover[5], poly_cur.cover[5] / std::max(1.0, poly_cur.box[5]), 10);
		}
		if ((mode & 0xf) == 4 && (mode & 0x200))
		{
			poly_race.quads += poly_cur.quads;
			for (int k = 0; k < kShapes; k++) { poly_race.shape[k] += poly_cur.shape[k]; poly_race.shape_box[k] += poly_cur.shape_box[k]; poly_race.shape_cover[k] += poly_cur.shape_cover[k]; }
			for (int si = 0; si < kStatScales; si++) { poly_race.box[si] += poly_cur.box[si]; poly_race.cover[si] += poly_cur.cover[si]; }
			poly_eff.push_back(float(poly_cur.cover[5] / std::max(1.0, poly_cur.box[5])));
			poly_race_frames++;
		}
	}
	poly_cur = PolyFrame{};
}

void MidVUnit::configure_screen()
{
	int r2 = m_video_regs[2], r5 = m_video_regs[5], r6 = m_video_regs[6];
	int r7 = m_video_regs[7], r10 = m_video_regs[10], r11 = m_video_regs[11];
	if (r6 == 0 || r11 == 0)
		return;
	auto pmod = [](int a, int n) { return ((a % n) + n) % n; };
	int max_x = pmod(r6 + r2 - r5, r6);
	int max_y = pmod(r11 + r7 - r10, r11);
	raster_sync();   // (the clip of the polygons still queued)
	m_htotal = r6;
	m_vtotal = r11;
	m_vis_w = std::min(max_x + 1, 512);
	m_vis_h = std::min(max_y + 1, 512);
	m_refresh_hz = VIDEO_PIXCLK / (double(m_htotal) * double(m_vtotal));
}

void MidVUnit::video_control_write(int reg, uint32_t data)
{
	uint16_t old = m_video_regs[reg];
	m_video_regs[reg] = uint16_t(data);
	if (reg == 0)
		m_irq_line = int(data & 0x1ff) + 1;
	if (old != m_video_regs[reg] && m_video_regs[6] != 0 && m_video_regs[11] != 0)
		configure_screen();
}

// copy rows [from,to] of the given page into the frame (as palette indices, high bit marks "index")
void MidVUnit::update_screen_rows(int from, int to, int page)
{
	from = std::max(from, 0);
	to = std::min(to, m_vis_h - 1);
	m_video_changed = true;
	if (m_raster)
	{
		// (after the polygons queued before it, on the rasteriser's thread)
		RasterCmd c; c.kind = RasterCmd::Rows; c.from = int16_t(from); c.to = int16_t(to); c.page = uint8_t(page);
		m_raster->push(c);
		return;
	}
	copy_screen_rows(from, to, page);
}

void MidVUnit::copy_screen_rows(int from, int to, int page)
{
	const uint16_t *base = &m_videoram[page ? 0x40000 : 0];
	for (int y = from; y <= to; y++)
	{
		uint32_t *dst = &m_frame[size_t(y) * FRAME_STRIDE];
		const uint16_t *src = base + size_t(y) * 512;
		uint32_t diff = 0;
		for (int x = 0; x < m_vis_w; x++)
		{
			const uint32_t v = src[x] & 0x7fff;
			diff |= dst[x] ^ v;
			dst[x] = v;
		}
		m_frame_differs |= diff != 0;
	}
}

void MidVUnit::page_control_write(uint32_t data)
{
	// Pictures in between (vunit_interp.cpp). Bit 0, the page on display, changes: the picture on it is complete. Bit 2,
	// the page that is drawn on, changes: a new picture begins there, and its record starts. The two are not the same
	// moment: Off Road Challenge begins the next picture before the finished one goes on display, and with the record
	// started at that later moment the first of its polygons - opponents' wheels - were missing from it and stood where
	// they had been (the user, 28 November 2026: the wheels in Mojave).
	if (quad_dump && m_page_control != uint16_t(data)) fprintf(quad_dump, "PCW %llu %d %X %X%c", (unsigned long long)m_frame_count, m_vpos, unsigned(m_page_control), unsigned(data), 10);
	if (m_gpu && interpolate && ((m_page_control ^ data) & 5))
	{
		gpu_flush_quads();
		if ((m_page_control ^ data) & 1) interp_flip(int(data & 1));
		if (((m_page_control ^ data) & 4) && int((data >> 2) & 1) != int(data & 1)) interp_begin(int((data >> 2) & 1));
	}
	if ((m_page_control ^ data) & 1) { page_flips++; if (quad_stats) poly_frame_end(); if (depth_stats) { depth_far_seen.push_back(m_depth_far_now); m_depth_far_now = 0; } }
	if (((m_page_control ^ data) & 1) && !m_gpu)
	{
		// the visible page flips: everything up to the current beam position was drawn from the old page
		int upto = m_vpos - 1;
		if (upto >= m_partial_next_row)
		{
			update_screen_rows(m_partial_next_row, upto, m_page_control & 1);
			m_partial_next_row = std::min(upto + 1, m_vis_h);
		}
	}
	m_page_control = uint16_t(data);
}

// ---- reference software rasterizer (bit-compatible with MAME's poly_manager usage) --------

namespace {

struct Vert { float x, y; float p[2]; };

inline int32_t round_coordinate(float value)
{
	float ipart = std::floor(value);
	float fpart = value - ipart;
	return int32_t(ipart) + ((fpart > 0.5f) ? 1 : 0);
}

struct Extent { int32_t startx, stopx; float pstart[2]; float dpdx[2]; };

template <int PARAMS, typename Fn>
void raster_polygon(const Vert *v, int clip_r, int clip_b, Fn &&scan)
{
	constexpr int NV = 4;
	float minx = v[0].x, maxx = v[0].x;
	int minv = 0, maxv = 0;
	for (int i = 1; i < NV; i++)
	{
		if (v[i].y < v[minv].y) minv = i;
		else if (v[i].y > v[maxv].y) maxv = i;
		minx = std::min(minx, v[i].x);
		maxx = std::max(maxx, v[i].x);
	}
	int32_t miny = round_coordinate(v[minv].y);
	int32_t maxy = round_coordinate(v[maxv].y);
	int32_t minyclip = std::max(miny, 0);
	int32_t maxyclip = std::min(maxy, clip_b + 1);
	if (maxyclip - minyclip <= 0)
		return;

	struct Edge { const Vert *v1, *v2; float dxdy; float dpdy[2]; };
	Edge fedge[NV - 1] = {}, bedge[NV - 1] = {};

	Edge *ep = &fedge[0];
	for (int cur = minv; cur != maxv; cur = (cur == NV - 1) ? 0 : cur + 1)
	{
		ep->v1 = &v[cur];
		ep->v2 = &v[(cur == NV - 1) ? 0 : cur + 1];
		if (ep->v1->y == ep->v2->y)
			continue;
		float ooy = 1.0f / (ep->v2->y - ep->v1->y);
		ep->dxdy = (ep->v2->x - ep->v1->x) * ooy;
		for (int k = 0; k < PARAMS; k++)
			ep->dpdy[k] = (ep->v2->p[k] - ep->v1->p[k]) * ooy;
		++ep;
	}
	ep = &bedge[0];
	for (int cur = minv; cur != maxv; cur = (cur == 0) ? NV - 1 : cur - 1)
	{
		ep->v1 = &v[cur];
		ep->v2 = &v[(cur == 0) ? NV - 1 : cur - 1];
		if (ep->v1->y == ep->v2->y)
			continue;
		float ooy = 1.0f / (ep->v2->y - ep->v1->y);
		ep->dxdy = (ep->v2->x - ep->v1->x) * ooy;
		for (int k = 0; k < PARAMS; k++)
			ep->dpdy[k] = (ep->v2->p[k] - ep->v1->p[k]) * ooy;
		++ep;
	}

	const Edge *ledge, *redge;
	if ((fedge[0].v1 == bedge[0].v1 && fedge[0].dxdy < bedge[0].dxdy) ||
	    (fedge[0].v1 != bedge[0].v1 && fedge[0].v1->x < bedge[0].v1->x))
	{
		ledge = fedge; redge = bedge;
	}
	else
	{
		ledge = bedge; redge = fedge;
	}

	for (int32_t scan_y = minyclip; scan_y < maxyclip; scan_y++)
	{
		float fully = float(scan_y) + 0.5f;
		while (fully > ledge->v2->y && fully < v[maxv].y) ++ledge;
		while (fully > redge->v2->y && fully < v[maxv].y) ++redge;
		float startx = ledge->v1->x + (fully - ledge->v1->y) * ledge->dxdy;
		float stopx = redge->v1->x + (fully - redge->v1->y) * redge->dxdy;
		int32_t istartx = round_coordinate(startx);
		int32_t istopx = round_coordinate(stopx);
		if (istartx > istopx) std::swap(istartx, istopx);
		istartx = std::max(istartx, 0);
		istopx = std::min(istopx, clip_r + 1);

		Extent e{};
		if (PARAMS > 0)
		{
			float ldy = fully - ledge->v1->y;
			float rdy = fully - redge->v1->y;
			float oox = 1.0f / (stopx - startx);
			for (int k = 0; k < PARAMS; k++)
			{
				float lp = ledge->v1->p[k] + ldy * ledge->dpdy[k];
				float rp = redge->v1->p[k] + rdy * redge->dpdy[k];
				float dpdx = (rp - lp) * oox;
				e.pstart[k] = lp + (float(istartx) + 0.5f - startx) * dpdx;
				e.dpdx[k] = dpdx;
			}
		}
		if (istartx >= istopx)
			istartx = istopx = 0;
		e.startx = istartx;
		e.stopx = istopx;
		scan(scan_y, e);
	}
}

} // namespace

void MidVUnit::draw_quad(const VQuad &q)
{
	const uint16_t *d = q.dma;
	Vert vert[4];
	for (int i = 0; i < 4; i++)
	{
		vert[i].x = float(int16_t(d[2 + i * 2])) + 0.5f;
		vert[i].y = float(int16_t(d[3 + i * 2])) + 0.5f;
		vert[i].p[0] = vert[i].p[1] = 0;
	}

	// make vertices inclusive of right/bottom points (clockwise assumed)
	{
		uint8_t rmask = 0, bmask = 0, eqmask = 0;
		for (int vn = 0; vn < 4; vn++)
		{
			Vert *c = &vert[vn], *n = &vert[(vn + 1) & 3];
			if (n->y == c->y && n->x == c->x) eqmask |= 1 << vn;
			if (n->y > c->y || (n->y == c->y && n->x < c->x)) rmask |= 1 << vn;
			if (n->x < c->x || (n->x == c->x && n->y < c->y)) bmask |= 1 << vn;
		}
		if (eqmask != 0x0f)
		{
			for (int vn = 0; vn < 4; vn++)
			{
				int eff = vn;
				while (eqmask & (1 << eff)) eff = (eff + 1) & 3;
				if (rmask & (1 << eff)) vert[vn].x += 0.001f;
				if (bmask & (1 << eff)) vert[vn].y += 0.001f;
			}
		}
	}

	uint16_t pixdata = d[1];
	const bool textured = ((d[0] & 0x300) == 0x100);
	uint16_t *dest = &m_videoram[q.page ? 0x40000 : 0];
	const int dither = (d[0] & 0x2000) ? 1 : 0;
	const int xstep = dither + 1;
	const int clip_r = m_vis_w - 1, clip_b = m_vis_h - 1;

	if (!textured)
	{
		pixdata += (d[0] & 0x00ff);
		raster_polygon<0>(vert, clip_r, clip_b, [&](int32_t y, const Extent &e) {
			uint16_t *row = dest + size_t(y) * 512;
			int startx = e.startx;
			startx += (y ^ startx) & dither;
			if (pixdata == 0 && xstep == 1)
				std::memset(&row[startx], 0, 2 * size_t(e.stopx - startx + 1));   // (sic) one extra pixel, as MAME
			else
				for (int x = startx; x < e.stopx; x += xstep)
					row[x] = pixdata;
		});
		return;
	}

	for (int i = 0; i < 4; i++)
	{
		vert[i].p[0] = float(d[10 + i] & 0xff) * 65536.0f + 32768.0f;
		vert[i].p[1] = float(d[10 + i] >> 8) * 65536.0f + 32768.0f;
	}
	const uint8_t *texbase = m_textureram.data() + (size_t(d[14]) * 256 & 0x3fffff);
	const uint32_t tmax = 0x3fffff - uint32_t(texbase - m_textureram.data());
	const int mode = (d[0] & 0xc00);   // 0x000 opaque, 0x800 transparent, 0xc00 masked transparent
	if (mode == 0x400)
	{
		// invalid combination: MAME falls back to a flat fill
		pixdata += (d[0] & 0x00ff);
		raster_polygon<0>(vert, clip_r, clip_b, [&](int32_t y, const Extent &e) {
			uint16_t *row = dest + size_t(y) * 512;
			int startx = e.startx;
			startx += (y ^ startx) & dither;
			if (pixdata == 0 && xstep == 1)
				std::memset(&row[startx], 0, 2 * size_t(e.stopx - startx + 1));
			else
				for (int x = startx; x < e.stopx; x += xstep)
					row[x] = pixdata;
		});
		return;
	}
	if (mode == 0xc00)
		pixdata += (d[0] & 0x00ff);

	raster_polygon<2>(vert, clip_r, clip_b, [&](int32_t y, const Extent &e) {
		uint16_t *row = dest + size_t(y) * 512;
		int startx = e.startx;
		const int stopx = e.stopx;
		int32_t u = int32_t(e.pstart[0]);
		int32_t v = int32_t(e.pstart[1]);
		int32_t dudx = int32_t(e.dpdx[0]);
		int32_t dvdx = int32_t(e.dpdx[1]);
		if (xstep == 2)
		{
			if ((y ^ startx) & 1)
			{
				startx++;
				u += dudx;
				v += dvdx;
			}
			dudx *= 2;
			dvdx *= 2;
		}
		// (the three modes as loops of their own, without the debugging pixel's test: the loop below is the reference and
		//  runs only on the row of that pixel. The inner loop was a seventh of the time on the cabinet's Cortex-A53.)
		if (y != dbg_py)
		{
			auto span = [&](auto put) {
				for (int x = startx; x < stopx; x += xstep)
				{
					const uint32_t ti = uint32_t(((v >> 8) & 0xff00) + (u >> 16));
					put(row[x], ti <= tmax ? texbase[ti] : uint8_t(0));
					u += dudx;
					v += dvdx;
				}
			};
			if (mode == 0x000) span([&](uint16_t &px, uint8_t pix) { px = uint16_t(pixdata + pix); });
			else if (mode == 0x800) span([&](uint16_t &px, uint8_t pix) { if (pix != 0) px = uint16_t(pixdata + pix); });
			else span([&](uint16_t &px, uint8_t pix) { if (pix != 0) px = uint16_t(pixdata); });
			return;
		}
		for (int x = startx; x < stopx; x += xstep)
		{
			uint32_t ti = uint32_t(((v >> 8) & 0xff00) + (u >> 16));
			uint8_t pix = ti <= tmax ? texbase[ti] : 0;
			if (x == dbg_px && y == dbg_py)
			{
				const uint32_t rgb = m_palette_rgb[(pixdata + pix) & 0x7fff];
				std::fprintf(stderr, "PIX f%llu flags=%04X pal=%04X tex=%04X u=%d v=%d texel=%06X index=%02X rgb=%06X  row:", (unsigned long long)m_frame_count, d[0], pixdata, d[14],
				             u >> 16, v >> 16, uint32_t(texbase - m_textureram.data()) + ti, pix, rgb & 0xffffff);
				for (int k = -3; k <= 3; k++) { const uint32_t t2 = ti + uint32_t(k); std::fprintf(stderr, " %02X", t2 <= tmax ? texbase[t2] : 0); }
				std::fprintf(stderr, "  quad (%d,%d)(%d,%d)(%d,%d)(%d,%d)\n", int16_t(d[2]), int16_t(d[3]), int16_t(d[4]), int16_t(d[5]), int16_t(d[6]), int16_t(d[7]), int16_t(d[8]), int16_t(d[9]));
			}
			if (mode == 0x000)
				row[x] = pixdata + pix;
			else if (mode == 0x800)
			{
				if (pix != 0) row[x] = pixdata + pix;
			}
			else
			{
				if (pix != 0) row[x] = pixdata;
			}
			u += dudx;
			v += dvdx;
		}
	});
}

// ---------------------------------------------------------------------------------------
// frame execution
// ---------------------------------------------------------------------------------------

// The video hardware fed from a recording (midvunit.h). A picture runs from the start of one vertical blank to the
// start of the next, as the other emulator counts them: the rows are taken when the blank begins.
void MidVUnit::replay_access(uint32_t when, bool read, offs_t addr, uint32_t data)
{
	const int vpos = (m_vis_h + int(uint64_t(when) * uint64_t(m_vtotal) >> 16)) % std::max(m_vtotal, 1);
	if (m_replay_vblank && vpos < m_vis_h) { m_replay_vblank = false; m_partial_next_row = 0; }
	m_vpos = vpos;
	if (read) bus_read(addr); else bus_write(addr, data);
}

void MidVUnit::replay_frame_end()
{
	if (m_gpu && !gpu_hidden)
	{
		// a graphics backend: what run_frame does when the vertical blank begins
		m_present_page = m_page_control & 1;
		gpu_flush_quads();
		gpu_sync_state();
		for (int pg = 0; pg < 2; pg++)
		{
			if (m_wide && m_cpu_page_writes[pg] > 512u * 400u / 2) m_gpu->clear_margins(pg);
			m_cpu_page_writes[pg] = 0;
		}
		m_gpu->latch(m_present_page, m_vis_h);
		m_display_dirty = true;
		m_replay_vblank = true;
		m_frame_count++;
		return;
	}
	if (m_replay_vblank) m_partial_next_row = 0;   // (no access in the visible part of this picture)
	if (m_partial_next_row < m_vis_h) update_screen_rows(m_partial_next_row, m_vis_h - 1, m_page_control & 1);
	m_partial_next_row = m_vis_h;
	m_replay_vblank = true;
	m_frame_count++;
	for (int y = 0; y < m_vis_h; y++)
	{
		uint32_t *row = &m_frame[size_t(y) * FRAME_STRIDE];
		for (int x = 0; x < m_vis_w; x++)
			row[x] = m_palette_rgb[row[x] & 0x7fff];
	}
}

void MidVUnit::raster_sync() { if (m_raster) m_raster->sync(); }
void MidVUnit::frame_sync()
{
	raster_sync();
	if (dcs_pipelined()) dcs_deliver(true);   // (the sound CPU caught up: all of the frame's sound handed on)
}

void MidVUnit::raster_run(const RasterCmd &c)
{
	if (c.kind == RasterCmd::Quad) draw_quad(c.q);
	else if (c.kind == RasterCmd::Pin) { os::pin_thread_to_core(c.page); os::thread_raise_priority(); }
	else if (c.kind == RasterCmd::Rows) copy_screen_rows(c.from, c.to, c.page);
	else
	{
		// the frame's end: the palette as it was then (the snapshot), the picture handed on
		const uint32_t *pal = m_pal_snap[c.page & 1].data();
		for (int y = 0; y < (palette_on_display ? 0 : m_vis_h); y++)
		{
			uint32_t *row = &m_frame[size_t(y) * FRAME_STRIDE];
			for (int x = 0; x < m_vis_w; x++)
				row[x] = pal[row[x] & 0x7fff];
		}
		// handed on only when it changed: rows copied this frame, or the palette not the one last handed on (a fade). The
		// game makes a new picture every second vertical blank in a race - handing on the same one again had the Android
		// program swap the display's buffer 58 times a second, and each swap costs the emulation's cores time.
		const uint64_t gen = m_pal_snap_gen[c.page & 1];
		if (on_frame_ready && (m_frame_differs || gen != m_pal_handed_gen))
		{
			on_frame_ready(m_frame.data(), m_vis_w, m_vis_h, pal);
			m_pal_handed_gen = gen;
			m_frame_differs = false;
		}
	}
}

bool MidVUnit::run_frame()
{
	if (raster_thread && !m_raster && !m_gpu)
	{
		m_raster = std::make_unique<RasterWorker>([this](const RasterCmd &c) { raster_run(c); });
		if (raster_core >= 0) { RasterCmd pin; pin.kind = RasterCmd::Pin; pin.page = uint8_t(raster_core); m_raster->push(pin); }
	}
	if (m_cpu->crashed)
	{
		// the program left its code (see tms320c3x_device::crashed): the board resets, as the cabinet's watchdog makes it
		m_cpu->crashed = false;
		watchdog_resets++;
		reset();
	}
	if (car_log_frames > 0) car_log_frames--;
	if (link.active()) link.poll();
	if (m_wz.full > 0) world_zone_lookahead();
	if (m_world && m_wide)
	{
		// the ground colour for the next picture: taken over when there is none yet or the textures changed (another
		// track), or when a different one has been the largest for half a second (not at every other field of grass)
		if (m_gnd_now.area > 3000)
		{
			const int d = std::abs(m_gnd_now.rgb[0] - m_gnd.rgb[0]) + std::abs(m_gnd_now.rgb[1] - m_gnd.rgb[1]) + std::abs(m_gnd_now.rgb[2] - m_gnd.rgb[2]);
			m_gnd_other = d > 60 ? m_gnd_other + 1 : 0;
			if (!m_gnd_valid || m_gnd_other > 30) { m_gnd = m_gnd_now; m_gnd_valid = true; m_gnd_other = 0; }
		}
		m_gnd_now = Ground{};
		// (...and none under water - Hawaii's tunnel: there is no ground beside the road there, the coast's would stay
		// below the sea's backdrop, and a car that drives alongside for a second was taken for ground - a band of its
		// paint along the horizon outside the windows. The strip below the backdrop is then in the backdrop's own colour.)
		if (!in_race() || world_under_water()) m_gnd_valid = false;
	}
	if (m_frame_count > wide_log_from)
	{
		const uint32_t fa = m_world ? world_flags_addr() : 0;
		fprintf(stderr, "WIDE f%llu mode %X flags %X bd_age %lld shown %d quads %d 3d %d 2d %d bd %d full_flat %d full_tex %d 2d_full %d 2d_big %d%c", (unsigned long long)(m_frame_count - 1),
		        fa ? m_ram0[fa - 1] : (m_ram0[0xC8F5] & 0xf), fa ? m_ram0[fa] : (m_ram0[0xC8F5] >> 4), (long long)(m_frame_count - m_bd_frame), int(world_shown()),
		        m_wc.quads, m_wc.d3, m_wc.d2, m_wc.bd, m_wc.full_flat, m_wc.full_tex, m_wc.d2_full, m_wc.d2_big, 10);
		m_wc = WideCount{};
	}
	quads_frame_before = quads_last_frame;
	quads_last_frame = 0;
	m_frame_cpu0 = perf_cpu_ms - perf_feed_ms;
	update_clock();
	// the garage of the car selection: mode MINTRO with the selectable cars (object ids 0x481..0x484, INTRO.ASM ROUNDER)
	// on one of the object lists
	m_garage = false;
	// The longer active window of the object lists must not apply while the car drives out of the garage (mode MINTRO,
	// INTRO.ASM ZOOMTOCAR / MOVELOOP): the game steers it like a drone to the first road piece, and in Chicago, where streets
	// lie close together, the wider window puts other streets' pieces under the car: it never arrives and the race never
	// starts. The window is the original one until the race mode is set.
	if (m_activehi_addr)
	{
		// (26 November 2026: what goes wrong is the drone's target, not its steering. Before the drive the game takes the
		// second piece of the active road list as the place to drive to (INTRO.ASM, before MOVELOOP: DYNALIST_TRUEBEGIN,
		// OLINK4) and drives until the car is within 700 units of it. With the longer window the list begins further back
		// - in Chicago with pieces that lie before the start - so the target is a place the car never comes to. The
		// window is therefore the original one until the target is taken, and the longer one from MOVELOOP on: the far
		// scenery is there while the car drives onto the track, in every race. MOVELOOP is known for 4.4 and 4.5.)
		if ((m_ram0[0xC8F5] & 0xf) != 3) m_intro_target = false;
		const bool original_window = (m_ram0[0xC8F5] & 0xf) == 3 && !(intro_long_window && m_intro_target);
		const double k = original_window ? 1.0 : double(rom_patches.draw_distance_pct) / 100.0;
		m_ram0[m_activehi_addr] = uint32_t(75000 * k);
		m_ram0[m_activehi_addr + 1] = uint32_t(80000 * k);
	}
	// the map stays open through the initials and the continue screen, until the next race (or the attract mode) starts
	{ const uint32_t mm = m_ram0[0xC8F5] & 0xf; if (mm == 4 || mm == 2 || mm == 1) m_map_full = false; }
	if (m_wide && !m_world && (m_ram0[0xC8F5] & 0xf) == 3)
		for (uint32_t list = 0x40; list <= 0x41 && !m_garage; list++)
		{
			uint32_t o = ram_peek(m_ram0[list]);
			for (int n = 0; o && n < 3000; n++)
			{
				const uint32_t *w = o + 0xF < m_ram0.size() ? &m_ram0[o] : (o >= 0x400000 && o - 0x400000 + 0xF < m_ram1.size()) ? &m_ram1[o - 0x400000] : nullptr;
				if (!w) break;
				if (w[0xF] >= 0x481 && w[0xF] <= 0x484) { m_garage = true; break; }
				o = w[0];
			}
		}
	m_video_changed = false;
	m_partial_next_row = 0;

	const double cycles_per_frame = double(CPU_HZ) / m_refresh_hz;
	const double cycles_per_line = cycles_per_frame / double(m_vtotal);
	const bool sync = steady_cadence == 3 && m_sync_ready;

	for (m_vpos = 0; m_vpos < m_vtotal; m_vpos++)
	{
		// visible area ends here: draw the remainder of the visible page (vblank start)
		if (m_vpos == m_vis_h && m_gpu && !gpu_hidden)
		{
			// vblank: freeze what the monitor shows (the game already starts drawing the next frame)
			m_present_page = m_page_control & 1;
			gpu_flush_quads();
			gpu_sync_state();
			const bool between = interpolate && m_ip_steps && m_ip_i < m_ip_steps && m_present_page == m_ip_page;
			if (page_flips != m_latched_flips || m_present_page != m_latched_page || m_front_drawn || m_cpu_page_writes[m_present_page]) m_display_dirty = true;
			m_latched_flips = page_flips; m_latched_page = m_present_page; m_front_drawn = false;
			// The game clears a page either with a full-screen fill (stretched over the margins in gpu_add_quad) or, for boot and
			// test screens, by writing the video RAM itself. Only the latter leaves stale 3D in the widescreen margins, so they are
			// cleared when the CPU rewrote most of a page since the last vblank. (Not "no polygons this frame": the game also holds a
			// finished 3D picture for many vblanks while it loads, and the margins must stay.)
			for (int pg = 0; pg < 2; pg++)
			{
				if (m_wide && m_cpu_page_writes[pg] > 512u * 400u / 2) { m_gpu->clear_margins(pg); if (interpolate) interp_record_margins(pg); }
				m_cpu_page_writes[pg] = 0;
			}
			// pictures in between: the vblanks before the new picture's last show the way to it from the picture before
			if (m_ip_shown) { m_display_dirty = true; m_ip_shown = false; }
			if (between)
			{
				if (m_ip_ready != m_ip_i) { tween_run(m_ip_page, float(m_ip_i) / float(m_ip_steps)); interp_draw(float(m_ip_i) / float(m_ip_steps), m_ip_page, true); }   // (else: drawn ahead)
				m_ip_ready = 0;
				m_ip_i++;
				m_gpu->latch(2, m_vis_h);
				m_display_dirty = true; m_ip_shown = true;
			}
			else m_gpu->latch(m_present_page, m_vis_h);
			// The picture the game shows next, a vblank ahead. The game has sent it and waits for its turn; when that
			// is due at this very vblank (the game swaps the pages right after this line, at the pace it has kept), its
			// polygons are found now (interp_match) and the first picture on the way to it is drawn now, on page 2 - the
			// renderer works on it while the game computes the picture after. Done when the pages are swapped instead,
			// all of it came after the game's work, in the same sixtieth of a second as the picture's own drawing, and
			// with a long draw distance at a high resolution that did not fit (the user, 28 November 2026: Cruis'n World in
			// fullscreen at 48.7 frames a second). If the game does not swap after all, or adds to the picture, or
			// changes its pace, the work is done again where it was done before (interp_flip).
			if (interpolate && !between && m_ip_spacing >= 2 && m_ip_spacing <= 4 && int(m_frame_count - m_ip_flip_frame) == m_ip_spacing)
			{
				const int back = (m_page_control >> 2) & 1;
				const RecPage &rb = m_rec[back];
				if (back != m_present_page && rb.valid && rb.q.size() >= 64 && m_ip_prev_valid)
				{
					if (!(m_ip_m_valid && m_ip_m_page == back && m_ip_m_n == rb.q.size())) interp_match(back);
					if (m_ip_m_ok && !(m_ip_pre_valid && m_ip_pre_page == back && m_ip_pre_n == rb.q.size() && m_ip_pre_cmds == rb.cmd.size()))
					{
						tween_run(back, 1.0f / float(m_ip_spacing)); interp_draw(1.0f / float(m_ip_spacing), back, false);
						m_gpu->flush();   // (to the renderer now: it is to work while the game does, not after)
						m_ip_pre_valid = true; m_ip_pre_page = back; m_ip_pre_n = rb.q.size(); m_ip_pre_cmds = rb.cmd.size(); m_ip_pre_steps = m_ip_spacing;
					}
				}
			}
		}
		if (m_vpos == m_vis_h && m_sel_on)
			if (const uint32_t fa = world_flags_addr(); !fa || m_ram0[fa - 1] != 3) { sel_release(); m_sel_on = false; }   // (no texture write may follow the end of the selection)
		if (m_vpos == m_vis_h && texrepl.active()) texrepl.tick(m_textureram.data(), m_palette_rgb.data());
		if (m_vpos == m_vis_h && !m_gpu)
		{
			if (m_partial_next_row < m_vis_h)
				update_screen_rows(m_partial_next_row, m_vis_h - 1, m_page_control & 1);
			m_partial_next_row = m_vis_h;
		}

		// scanline interrupt (level triggered, released ~40 ns later)
		// (before the program has set the video timing there is no interrupt line: it runs once per frame all the same)
		const bool no_irq_line = m_irq_line < 0 || m_irq_line >= m_vtotal;
		if (sync && (m_vpos == m_irq_line || (no_irq_line && m_vpos == 0)))
		{
			if (!no_irq_line)
			{
				m_cpu->set_input(0, ASSERT_LINE);
				run_to_hold(2);
				m_cpu->set_input(0, CLEAR_LINE);
			}
			const int64_t per_vblank = int64_t(cycles_per_frame) * m_oc_q4 / 4;
			m_sync_ahead_max = uint64_t(cycles_per_frame);
			// (how far the main loop may run in one vblank: see sync_budget_vblanks)
			const int budget = sync_budget_vblanks > 0 ? sync_budget_vblanks : m_offroad ? 1 : 8;
			bool held = run_to_hold(m_sync_alive > 0 ? per_vblank * budget : per_vblank);
			// the A-D converter's "done" interrupts, each of which starts the next conversion: emulated time stands still
			// while the program runs, so they are delivered here, one after the other
			for (int k = 0; k < 8 && held && m_adc_event != ~0ull; k++)
			{
				m_adc_event = ~0ull;
				adc_conversion_done();
				held = run_to_hold(per_vblank);
			}
			sync_frames++;
				if (!held) sync_unheld++;
			if (m_sync_alive > 0) m_sync_alive--;
		}
		else if (m_vpos == m_irq_line && !sync)
		{
			catch_up();
			m_cpu->set_input(0, ASSERT_LINE);
			m_slice_len = 2;
			run_cpu(2);
			m_cycles_total += 2;
			m_cpu->set_input(0, CLEAR_LINE);
			m_cycle_frac -= 2;
		}

		m_cycle_frac += cycles_per_line;
		int line_cycles = int(m_cycle_frac);
		m_cycle_frac -= line_cycles;
		if (sync)
		{
			const uint64_t used = std::min<uint64_t>(m_sync_ahead, uint64_t(line_cycles));
			m_sync_ahead -= used;
			m_cycles_total += uint64_t(line_cycles) - used;
			sync_dcs();
			continue;
		}

		while (line_cycles > 0)
		{
			int slice = line_cycles;
			if (m_adc_event != ~0ull)
			{
				int64_t until = int64_t(m_adc_event) - int64_t(m_cycles_total);
				if (until <= 0)
				{
					m_adc_event = ~0ull;
					adc_conversion_done();
					continue;
				}
				if (until < slice)
					slice = int(until);
			}
			m_slice_len = slice;
			int used = run_cpu(slice);
			m_cycles_total += uint64_t(used);
			line_cycles -= used;
			if (m_adc_event != ~0ull && m_cycles_total >= m_adc_event)
			{
				m_adc_event = ~0ull;
				adc_conversion_done();
			}
		}
	}
	m_frame_count++;
	dcs_end_frame();

	if (m_raster)
	{
		// (the rasteriser's thread finishes the picture: the palette as it is now, in one of two snapshots - so at most two
		//  frames are in its queue)
		const int k = int(m_frame_count & 1);
		m_raster->wait_for(m_frame_end_at[k]);
		// (copied only when the palette changed since this snapshot was taken)
		if (m_pal_snap_gen[k] != m_pal_gen || m_pal_snap[k].size() != m_palette_rgb.size())
		{
			m_pal_snap[k].assign(m_palette_rgb.begin(), m_palette_rgb.end());
			m_pal_snap_gen[k] = m_pal_gen;
		}
		RasterCmd c; c.kind = RasterCmd::FrameEnd; c.page = uint8_t(k);
		m_frame_end_at[k] = m_raster->push(c);
		return m_video_changed;
	}
	// convert the indexed frame to RGB with the palette as it is at end of frame
	for (int y = 0; y < (m_gpu || palette_on_display ? 0 : m_vis_h); y++)
	{
		uint32_t *row = &m_frame[size_t(y) * FRAME_STRIDE];
		for (int x = 0; x < m_vis_w; x++)
			row[x] = m_palette_rgb[row[x] & 0x7fff];
	}
	return m_video_changed;
}

// ---------------------------------------------------------------------------------------
// NVRAM
// ---------------------------------------------------------------------------------------

void MidVUnit::load_default_nvram()
{
	std::fill(m_nvram.begin(), m_nvram.end(), 0xffffffffu);
	if (m_world)
	{
		fill_world_default_nvram(m_nvram, m_rom_version);
		return;
	}
	if (m_offroad) { fill_offroad_default_nvram(m_nvram); return; }
	for (const NvPair &p : kDefaultNvram)
		if (p.index < m_nvram.size())
			m_nvram[p.index] = p.value;
	cmos::set(m_nvram, cmos::ADJ_FREE_PLAY, 1);   // free play by default: a PC has no coin slot
}

bool MidVUnit::load_nvram(const std::string &path)
{
	FILE *f = std::fopen(path.c_str(), "rb");
	if (!f)
		return false;
	std::vector<uint32_t> tmp(m_nvram.size());
	size_t n = std::fread(tmp.data(), 4, tmp.size(), f);
	std::fclose(f);
	if (n != tmp.size())
		return false;

	// The control calibration (CMOS words 8..31) is fixed by design: wheel 0x10..0xf0 with centre 0x80 and
	// pedals 0..0xff, exactly what the input layer produces. A file carrying other calibration values
	// (e.g. from an older build or a service-menu recalibration) is rejected so the wheel stays centred.
	if (m_offroad)
	{
		if (!cmos::world_checksum_ok(tmp)) return false;   // (the game would restore its factory settings, and with them its own calibration)
	}
	else if (!m_world)
	{
		for (const NvPair &p : kDefaultNvram)
			if (p.index >= 8 && p.index < 32 && tmp[p.index] != p.value)
				return false;
	}
	else
	{
		for (const int index : {15, 19, 23, 27, 35, 39})
			if (tmp[index] == 0 || tmp[index] == 0xffffffffu)
				return false;  // an older blank World save still needs calibration
		if (!cmos::world_checksum_ok(tmp)) return false;
	}

	m_nvram = tmp;
	return true;
}

bool MidVUnit::save_nvram(const std::string &path) const
{
	FILE *f = std::fopen(path.c_str(), "wb");
	if (!f)
		return false;
	size_t n = std::fwrite(m_nvram.data(), 4, m_nvram.size(), f);
	std::fclose(f);
	return n == m_nvram.size();
}


// ---------------------------------------------------------------------------------------
// GPU feed
// ---------------------------------------------------------------------------------------

void MidVUnit::attach_video_backend(IVideoBackend *gpu)
{
	m_gpu = gpu;
	m_gq.clear();
	m_gs.clear();
	m_gz.clear();
	m_gseg.clear();
	m_gq.reserve(4096);
	if (!gpu)
		return;
	// everything the GPU knows is stale: push full palette / texture state on the next sync
	m_pal_lo = 0; m_pal_hi = 0x7fff;
	m_tex_lo = 0; m_tex_hi = 16383;
	m_repl_pending = texrepl.layers() > 0;
	for (int pg = 0; pg < 2; pg++)
	{
		m_ovl_lo[pg] = 0; m_ovl_hi[pg] = 511;
		// replay whatever the CPU drew so far as overlay content
		for (size_t i = 0; i < 0x40000; i++)
			m_cpu_layer[size_t(pg) * 0x40000 + i] = uint16_t((m_videoram[size_t(pg) * 0x40000 + i] & 0x7fff) | 0x8000);
	}
}

// The picture after frames nobody saw (gpu_hidden): what those frames left for the GPU - the palette, texture and
// CPU-drawn rows they changed, the margins to clear - goes over now, once, and the page on display is shown.
void MidVUnit::gpu_show()
{
	if (!m_gpu)
		return;
	gpu_hidden = false;
	m_present_page = m_page_control & 1;
	gpu_flush_quads();
	gpu_sync_state();
	for (int pg = 0; pg < 2; pg++)
	{
		if (m_wide && m_cpu_page_writes[pg] > 512u * 400u / 2) m_gpu->clear_margins(pg);
		m_cpu_page_writes[pg] = 0;
	}
	m_gpu->latch(m_present_page, m_vis_h);
	m_display_dirty = true;
	m_latched_flips = page_flips; m_latched_page = m_present_page; m_front_drawn = false;
}

void MidVUnit::gpu_sync_state()
{
	if (!m_gpu)
		return;
	if (m_ui_active)
	{
		// the game draws again: the palette entries the pause menu borrowed get the game's colours back
		m_ui_active = false;
		m_pal_lo = std::min(m_pal_lo, m_ui_lo); m_pal_hi = std::max(m_pal_hi, m_ui_hi);
		m_ui_lo = 0x7fffffff; m_ui_hi = -1;
	}
	if (m_repl_pending)
	{
		m_repl_pending = false;
		if (m_gpu->init_replacements(texrepl.hd_w(), texrepl.hd_h(), texrepl.layers(), true, TexRepl::ref_w(), TexRepl::ref_h(), texture_mipmaps ? texrepl.mips() : 1))
			for (int i = 0; i < texrepl.layers(); i++)
			{
				m_gpu->upload_replacement(i, texrepl.layer_hd(i).data());
				m_gpu->upload_reference(i, texrepl.layer_ref(i).data());
			}
		texrepl.release_layers();
	}
	if (m_pal_hi >= 0)
	{
		if (interpolate) interp_note_state(false, m_pal_lo, m_pal_hi);
		m_gpu->upload_palette(m_palette_rgb.data(), m_pal_lo, m_pal_hi);
		m_pal_lo = 0x7fffffff; m_pal_hi = -1;
	}
	if (m_tex_hi >= 0)
	{
		if (interpolate) interp_note_state(true, m_tex_lo, m_tex_hi);
		m_gpu->upload_texture_rows(m_textureram.data(), m_tex_lo, m_tex_hi);
		m_tex_lo = 0x7fffffff; m_tex_hi = -1;
	}
	// the CPU-drawn layer (HUD text, gauges) follows the same placement as the 2D quads
	int l = m_wide, c = m_wide, r = m_wide;
	if (m_hud_spread > 0 && hud_shown())
	{
		l = int(std::lround(m_wide * (1.0f - m_hud_spread)));
		r = int(std::lround(m_wide * (1.0f + m_hud_spread)));
	}
	m_gpu->set_overlay_offsets(l, c, r);
	for (int pg = 0; pg < 2; pg++)
	{
		if (m_ovl_hi[pg] < 0)
			continue;
		uint16_t *layer = m_cpu_layer.data() + size_t(pg) * 0x40000;
		// World updates small HUD regions when the shifter changes. Uploading just
		// those rows leaves valid pixels from the previous overlay in the GPU texture.
		// The CPU layer has already cleared their valid bits, so refresh it all.
		const int first = m_world ? 0 : m_ovl_lo[pg];
		const int last = m_world ? 511 : m_ovl_hi[pg];
		if (interpolate) interp_record_overlay(pg, layer, first, last, l, c, r);
		m_gpu->upload_overlay(pg, layer, first, last);
		// pixels are consumed: clear the valid bits of the uploaded rows
		for (int y = first; y <= last; y++)
			for (int x = 0; x < 512; x++)
				layer[size_t(y) * 512 + x] &= 0x7fff;
		m_ovl_lo[pg] = 0x7fffffff; m_ovl_hi[pg] = -1;
	}
}

void MidVUnit::gpu_flush_quads()
{
	if ((!m_gpu && !m_is_twin) || m_gseg.empty())
		return;
	pieces_flush();
	if (m_tw_run)
	{
		// (the second run of the drawing routine: into its own record, not to the renderer)
		interp_record_batch(m_tw_rec);
		m_gq.clear(); m_gq_z.clear(); m_gs_obj.clear(); m_gs_depth.clear(); m_gs.clear(); m_gz.clear(); m_gseg.clear();
		m_gq_tag.clear(); m_gs_tag.clear(); m_gz_tag.clear();
		return;
	}
	PerfTimer pt(perf_feed_ms);
	perf_quads += m_gq.size();
	gpu_sync_state();
	if (!m_gq.empty() && m_gq_page == int(m_page_control & 1)) m_front_drawn = true;   // drawn into the page that is on display
	if (interpolate) interp_record_batch(m_rec[m_gq_page & 1]);
	// quads and (modern) shadow passes go out in the order the game sent them, but together: the backend sees all quads
	// before the first is painted, and need not shade what a later one hides (IVideoBackend::occlude)
	m_gpu->occlude(m_gq_page, m_gq.data(), int(m_gq.size()));
	// scene_depth: what a car is tested against is the plain quads painted before it in this batch (m_painted), and
	// what is right in front of the camera is not tested at all (car_tested)
	m_gq_z.resize(scene_depth ? m_gq.size() : 0, {0.0f, 0.0f, 0.0f, 0.0f});
	m_gs_obj.resize(scene_depth ? m_gs.size() : 0, 0u);
	m_gs_depth.resize(scene_depth ? m_gs.size() : 0, 0.0f);
	if (scene_depth)
	{
		m_cars.clear();
		for (const GSeg &s : m_gseg)
		{
			if (s.kind < 2) continue;
			float nearest = 1e30f;
			for (int i = 0; i < s.count; i++)
				for (int k = 0; k < 4; k++)
					if (const float z = s.kind == 2 ? m_gz[size_t(s.first + i)].zp[k] : m_gq_z[size_t(s.first + i)][size_t(k)]; z > 0.0f) nearest = std::min(nearest, z);
			m_cars.push_back({s.obj, nearest});
		}
	}
	painted_reset();
	// The shadow batches are worked out before anything is painted and announced to the renderer, which can then make
	// the masks of many of them at once (IVideoBackend::shadows_ahead; Cruis'n World has some 260 a picture at 400 %
	// draw distance). scene_depth: a shadow whose car is hidden behind the ground at that place is not painted - by
	// what is painted before it, so the order is walked here as below.
	m_shadow_q.clear();
	m_shadow_runs.clear();
	for (const GSeg &s : m_gseg)
	{
		if (s.kind == 1)
		{
			const int first = int(m_shadow_q.size());
			for (int i = s.first; i < s.first + s.count; i++)
				if (!scene_depth || !shadow_hidden(m_gs[size_t(i)], m_gs_obj[size_t(i)], m_gs_depth[size_t(i)], m_gq.data(), m_gq_z.data(), m_gq.size())) m_shadow_q.push_back(m_gs[size_t(i)]);
			m_shadow_runs.push_back({first, int(m_shadow_q.size()) - first});
		}
		else if (scene_depth && (s.kind == 0 || s.kind == 3)) m_painted.push_back({s.first, s.count});
	}
	if (!m_shadow_runs.empty())
	{
		painted_reset();
		m_gpu->shadows_ahead(m_gq_page, m_shadow_q.data(), m_shadow_runs.data(), int(m_shadow_runs.size()));
	}
	size_t shadow_run = 0;
	for (const GSeg &s : m_gseg)
	{
		perf_draws++;
		if (s.kind == 1)
		{
			const std::pair<int, int> run = m_shadow_runs[shadow_run++];
			if (run.second > 0) m_gpu->draw_shadows(m_gq_page, m_shadow_q.data() + run.first, run.second);
		}
		else if (s.kind == 0) { m_gpu->draw(m_gq_page, m_gq.data() + s.first, s.count); if (scene_depth) m_painted.push_back({s.first, s.count}); }
		else if (s.kind == 3)
		{
			m_test_q.assign(m_gq.begin() + s.first, m_gq.begin() + s.first + s.count);
			for (int i = 0; i < s.count; i++) for (int k = 0; k < 4; k++) m_test_q[size_t(i)].zp[k] = m_gq_z[size_t(s.first + i)][size_t(k)];
			car_draw(m_gq_page, m_gq.data(), m_gq_z.data(), m_gq.size(), m_test_q.data(), m_gq.data() + s.first, s.count, false, car_tested(s.obj, s.count), s.count);
			m_painted.push_back({s.first, s.count});
		}
		else
		{
			// One car. Its depth runs from the nearest point (1) to the farthest (above 0): zmin / z, which is what a
			// flat polygon has linearly across the screen. Per quad the plane through its corners' values (least squares:
			// the corners of a quad need not lie in one plane), with the first corner as origin. Quads in the same
			// plane - a number plate on the bumper - are decided by the order they came in: each lies a hair nearer than
			// the one before.
			GpuQuad *g = m_gz.data() + s.first;
			// A cut-out texture laid on the body - the number plate in its recess (measured on World's Venom: 9 units behind
			// the bumper's surface, of a car 1,000 long) - is modelled a little inside what it lies on and relied on being
			// painted later. Polygons with a keyed texture are therefore taken 30 units nearer: enough for such labels, and
			// far less than what separates a wheel from the body that should hide it (180 to 300). A label that is not keyed
			// gets no such shift - the plate of World's blue coupé is an opaque picture a few units inside the rear face,
			// painted eighteen polygons after it, and was lost. So the order itself is worth a little depth: every polygon
			// lies one unit nearer than the one before it (the last of a car of ninety polygons ninety units nearer than the
			// first), still less than a wheel's distance from the body.
			// (car_log_frames, set by --shot with CARZLOG: every polygon of every car in the next pictures, its corners' depth before the shift)
			if (car_log_frames > 0)
				for (int i = 0; i < s.count; i++)
					fprintf(stderr, "CARZ obj %06X q%d flags %04X pal %04X tex %04X uv %.0f,%.0f %.0f,%.0f %.0f,%.0f %.0f,%.0f z %.1f %.1f %.1f %.1f xy %.0f,%.0f %.0f,%.0f %.0f,%.0f %.0f,%.0f%c", s.obj, i,
					        g[i].flags & 0xffffu, g[i].pixdata & 0xffffu, g[i].texbase & 0x3fffu, g[i].t[0] - 0.5f, g[i].t[1] - 0.5f, g[i].t[2] - 0.5f, g[i].t[3] - 0.5f, g[i].t[4] - 0.5f, g[i].t[5] - 0.5f, g[i].t[6] - 0.5f, g[i].t[7] - 0.5f,
					        g[i].zp[0], g[i].zp[1], g[i].zp[2], g[i].zp[3], g[i].p[0], g[i].p[1], g[i].p[2], g[i].p[3], g[i].p[4], g[i].p[5], g[i].p[6], g[i].p[7], 10);
			// (vunit_interp.cpp: the pictures in between need it as well)
			car_draw(m_gq_page, m_gq.data(), m_gq_z.data(), m_gq.size(), g, nullptr, s.count, true, scene_depth && car_tested(s.obj, s.count), 0);
		}
	}
	if (!m_shadow_runs.empty()) m_gpu->shadows_ahead(m_gq_page, nullptr, nullptr, 0);
	m_gq.clear();
	m_gq_z.clear();
	m_gs_obj.clear();
	m_gs_depth.clear();
	m_gs.clear();
	m_gz.clear();
	m_gseg.clear();
	m_gq_tag.clear(); m_gs_tag.clear(); m_gz_tag.clear();
}

// car_depth. The games draw a car as one list of polygons in a fixed order - far wheels, body, near wheels - without
// any depth: when the car rolls on a kerb or turns in a spin, a wheel that the body should hide is painted over it (seen
// on the cabinet too, there a few pixels wide; at 8x with upscaled textures a wide band). The depth exists in the game,
// though: the object loop (PLTPOLY in DIRQ.ASM, the same code in World) projects the object's points into a list of
// x, y, z per point and plots each polygon from four indices into it, held in AR4, AR5, AR2 and AR3 (times 3) with IR0 at
// the list, AR0 at the object. When a polygon arrives, those are read: if the four points found there are the polygon's
// corners and the object is a car (class of its id: the player 100h, the others 200h), their z is the polygon's depth.
// Anything else - other objects, the near-clipped polygons (they come from a list of their own), the 2D pictures - fails
// that check and is painted in order as before.
// clean_cutouts. The parts of a car lie close together on its texture sheet, and a polygon with a keyed texture reads a
// rectangle of it: where the part does not fill its rectangle to the edge, texels of the neighbouring parts show - the
// Venom's wing mirrors have a few dark texels standing in the air on their outer side (at the arcade's resolution a pixel
// or two; with or without a texture pack). For such a polygon of a car the texels of its rectangle are grouped (texels
// that share a side): a group of less than a twelfth of the largest is a neighbour's edge or a stray texel, and the
// polygon is drawn only inside the box around all the others (what lies inside that box stays). lo / hi: the box's first and last column and row (8 bits each) within the
// polygon's texture window, for the high halves of GpuQuad::flags and GpuQuad::pixdata.
// Has the picture a polygon reads a checkerboard in itself (see gpu_add_quad)? Its solid texels are looked for: a texel
// with at least three see-through neighbours and the same texel across a corner, the two between them see-through.
// They lie at every other place ((column + row) & 1 is the same for all) and have one colour; a picture with fewer
// than 24 of one kind has no board (a thin slanted line reads the same way). Returns what the renderer is told in the
// texture base, or 0: bit 16 the picture has one, bit 17 where the solid texels lie, bits 18 to 25 their texel
// (kQuadFrag, which decides texel by texel what belongs to the board).
uint32_t MidVUnit::board_picture(const uint16_t *d)
{
	int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
	for (int i = 0; i < 4; i++)
	{
		const int u = d[10 + i] & 0xff, v = d[10 + i] >> 8;
		u0 = std::min(u0, u); u1 = std::max(u1, u); v0 = std::min(v0, v); v1 = std::max(v1, v);
	}
	const int w = u1 - u0 + 1, h = v1 - v0 + 1;
	if (w < 6 || h < 6) return 0;
	Board &b = m_boards[(uint64_t(d[14]) << 32) | uint64_t(u0) | (uint64_t(u1) << 8) | (uint64_t(v0) << 16) | (uint64_t(v1) << 24)];
	if (b.gen == m_tex_gen) return b.mark;
	b = Board{m_tex_gen, 0};
	auto at = [&](int x, int y) -> uint8_t {
		const size_t lin = size_t(d[14]) * 256 + size_t((v0 + y) & 255) * 256 + size_t(u0 + x);
		return lin < m_textureram.size() ? m_textureram[lin] : uint8_t(0);
	};
	std::array<int, 512> count{};   // (per texel and place)
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
		{
			const uint8_t t = at(x, y);
			if (t == 0 || (at(x, y - 1) == 0) + (at(x - 1, y) == 0) + (at(x + 1, y) == 0) + (at(x, y + 1) == 0) < 3) continue;
			for (int k = 0; k < 4; k++)
			{
				const int dx = k & 1 ? 1 : -1, dy = k & 2 ? 1 : -1;
				if (at(x + dx, y + dy) == t && at(x + dx, y) == 0 && at(x, y + dy) == 0) { count[size_t(t) * 2 + size_t((u0 + x + v0 + y) & 1)]++; break; }
			}
		}
	const size_t best = size_t(std::max_element(count.begin(), count.end()) - count.begin());
	if (count[best] >= 24) b.mark = 0x10000u | uint32_t(best & 1) << 17 | uint32_t(best >> 1) << 18;
	return b.mark;
}

// The HUD's pictures (hud: a polygon of the 2D routine) have such texels as well: Cruis'n World's rev counter has one
// solid texel in the top left corner of its picture, a dark dot standing on the road beside it in every race (the user,
// 12 December 2026; it is in the game's data and shows at the arcade's settings too). The picture itself reaches the
// rectangle's edges, so no box leaves the texel out: the polygon is drawn twice, once without the corner's row and once
// that row alone without the corner (lo2 / hi2: the second box, or 0). Only a single texel in a corner of the
// rectangle, beside a picture of 400 texels or more, is taken out this way: a letter's dot stays.
bool MidVUnit::cutout_clip(const uint16_t *d, uint32_t &lo, uint32_t &hi, bool hud, uint32_t &lo2, uint32_t &hi2)
{
	if ((d[0] & 0x2f00) != 0x0900) return false;   // textured, keyed (texel 0 see-through), not dithered
	const uint32_t id = hud ? 0u : ram_peek(m_cpu->reg(8) + 0xF);
	if (!hud && (id == 0xDEADBEEFu || ((id & 0xF00u) != 0x100u && (id & 0xF00u) != 0x200u))) return false;   // a car's (see car_quad_z)
	int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
	for (int i = 0; i < 4; i++)
	{
		const int u = d[10 + i] & 0xff, v = d[10 + i] >> 8;
		u0 = std::min(u0, u); u1 = std::max(u1, u); v0 = std::min(v0, v); v1 = std::max(v1, v);
	}
	const int w = u1 - u0 + 1, h = v1 - v0 + 1;
	if (w < 4 || h < 4 || (!hud && (w > 96 || h > 96)) || d[14] >= 0x4000) return false;
	Cutout &c = m_cutouts[(uint64_t(d[14]) << 32) | uint64_t(u0) | (uint64_t(u1) << 8) | (uint64_t(v0) << 16) | (uint64_t(v1) << 24)];
	if (c.gen != m_tex_gen)
	{
		c = Cutout{m_tex_gen, 0, 0, false, 0, 0};
		// the groups of solid texels in the rectangle
		std::vector<int> lab(size_t(w) * h, 0), stack;
		struct Grp { int n = 0, x0 = 999, x1 = -1, y0 = 999, y1 = -1; bool edge = false; };
		std::vector<Grp> grp(1);
		auto solid = [&](int x, int y) {
			const size_t lin = size_t(d[14]) * 256 + size_t((v0 + y) & 255) * 256 + size_t(u0 + x);
			return lin < m_textureram.size() && m_textureram[lin] != 0;
		};
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++)
			{
				if (lab[size_t(y) * w + x] || !solid(x, y)) continue;
				const int id2 = int(grp.size());
				grp.push_back(Grp{});
				stack.assign(1, y * w + x);
				lab[size_t(y) * w + x] = id2;
				while (!stack.empty())
				{
					const int p = stack.back(); stack.pop_back();
					const int px = p % w, py = p / w;
					Grp &g = grp[size_t(id2)];
					g.n++; g.x0 = std::min(g.x0, px); g.x1 = std::max(g.x1, px); g.y0 = std::min(g.y0, py); g.y1 = std::max(g.y1, py);
					if (px == 0 || py == 0 || px == w - 1 || py == h - 1) g.edge = true;
					for (int dy = -1; dy <= 1; dy++)
						for (int dx = -1; dx <= 1; dx++)
						{
							const int nx = px + dx, ny = py + dy;
							if ((dx != 0 && dy != 0) || nx < 0 || ny < 0 || nx >= w || ny >= h || lab[size_t(ny) * w + nx] || !solid(nx, ny)) continue;
							lab[size_t(ny) * w + nx] = id2;
							stack.push_back(ny * w + nx);
						}
				}
			}
		int largest = 0;
		for (const Grp &g : grp) largest = std::max(largest, g.n);
		int x0 = 999, x1 = -1, y0 = 999, y1 = -1, dropped = 0;
		for (size_t i = 1; i < grp.size(); i++)
		{
			const Grp &g = grp[i];
			if (g.n * 12 <= largest) { dropped++; continue; }   // a neighbour's edge, or stray texels beside the part
			x0 = std::min(x0, g.x0); x1 = std::max(x1, g.x1); y0 = std::min(y0, g.y0); y1 = std::max(y1, g.y1);
		}
		// (only when what is left stands clear of what was dropped: the box must not cut the part itself)
		if (hud)
		{
			for (size_t i = 1; i < grp.size() && largest >= 400; i++)
			{
				const Grp &g = grp[i];
				if (g.n != 1 || (g.x0 != 0 && g.x0 != w - 1) || (g.y0 != 0 && g.y0 != h - 1)) continue;
				const int ya = g.y0 == 0 ? 1 : 0, xb = g.x0 == 0 ? 1 : 0;   // (the rows without the corner's; the corner's row without it)
				c.clip = true;
				c.lo = uint32_t(u0) | (uint32_t(v0 + ya) << 8);
				c.hi = uint32_t(u1) | (uint32_t(v0 + ya + h - 2) << 8);
				c.lo2 = uint32_t(u0 + xb) | (uint32_t(v0 + g.y0) << 8);
				c.hi2 = uint32_t(u0 + xb + w - 2) | (uint32_t(v0 + g.y0) << 8);
				if (c.hi == 0 || c.hi2 == 0) c.clip = false;
				break;
			}
		}
		else if (dropped && x1 >= x0 && (x0 > 0 || y0 > 0 || x1 < w - 1 || y1 < h - 1))
		{
			c.clip = true;
			c.lo = uint32_t(u0 + x0) | (uint32_t(v0 + y0) << 8);
			c.hi = uint32_t(u0 + x1) | (uint32_t(v0 + y1) << 8);
			if (c.hi == 0) c.clip = false;
		}
	}
	lo = c.lo; hi = c.hi; lo2 = c.lo2; hi2 = c.hi2;
	return c.clip;
}

// How far the game draws, in the units of quad_z: an object whose nearest point is beyond it is left out (Cruis'n USA
// HIGH_CLIP_LEV8 = 80000 and the same in Cruis'n World, Off Road Challenge 47296), times the draw distance setting,
// which moves that limit. Measured: the farthest polygon of a picture lies at 78,000 (median) at 100 % in both Cruis'n
// games and at 300,000 at 400 %, at 46,800 in Off Road Challenge.
float MidVUnit::depth_far() const
{
	return (m_offroad ? 47296.0f : 80000.0f) * float(rom_patches.draw_distance_pct) / 100.0f;
}

bool MidVUnit::car_quad_z(const VQuad &q, float z[4], uint32_t &obj)
{
	if ((q.dma[0] & 0x2000) != 0) return false;   // (the car's shadow: dithered, on the ground)
	obj = m_cpu->reg(8);
	const uint32_t id = ram_peek(obj + 0xF);
	if (id == 0xDEADBEEFu || ((id & 0xF00u) != 0x100u && (id & 0xF00u) != 0x200u)) return false;
	return quad_z(q, z);
}

// The depth of any polygon the object loop plots (see car_depth above): the four points its indices name are read from
// the list of projected points; if they are the polygon's corners, their z is its depth. Polygons that do not come from
// that loop - the near-clipped ones, the 2D pictures, the sky - fail the check.
//
// What "depth" is near the camera (Cruis'n USA, Cruis'n World). The games do not divide by z: a point is put on the
// screen with a factor from a table, table[z / 16] (USA 4.5: ROM F00050, the pointer in RAM 0x52). From z = 1008 on
// that factor is 512 / (z + 1); nearer it is 1.5 * 3 ^ (-z / 1008), and behind the camera's plane 1.5 - 0.03 * z / 16
// (down to z = -1024): what comes close does not grow without bound, and what is beside or behind the camera still has
// a place on the screen. For the texture's perspective and for the way of a point between two pictures the depth that
// counts is 512 / factor - z itself far away, but 341 at z = 0 where z would say "at the camera".
static inline float eff_depth(float z)
{
	if (z >= 1008.0f) return z;
	if (z >= 0.0f) return (512.0f / 1.5f) * std::exp(z * (1.0986123f / 1008.0f));
	return 512.0f / (1.5f - 0.001875f * z);
}

// Off Road Challenge, the same: a point's depth is the index into the game's table of factors (1.63: at CB0FC7), an
// integer, or a float from the loop for small far objects. The table is 504 / z from z = 504 on and 2 - z / 504
// nearer, also behind the camera's plane; the depth that counts is 504 / factor.
static bool offroad_raw(uint32_t w, float &raw)
{
	if (int32_t(w) > -1500 && int32_t(w) < 0x00100000) raw = float(int32_t(w));
	else if (w >= 0x05000000u && w < 0x18000000u && !(w & 0x00800000u)) raw = float(c3x_to_double(w));
	else return false;
	return raw > -1500.0f && raw < 1e7f;
}
static inline float offroad_eff(float z) { return z >= 504.0f ? z : 504.0f / (2.0f - z / 504.0f); }
static bool offroad_depth(uint32_t w, float &out)
{
	float raw = 0;
	if (!offroad_raw(w, raw)) return false;
	out = offroad_eff(raw);
	return out >= 1.0f && out < 1e7f;
}

bool MidVUnit::quad_z(const VQuad &q, float z[4]) const
{
	return quad_points(q, z, nullptr);
}

// ...and, with xy, the corners' places on the screen as the game computed them (x0 y0 .. x3 y3; `subpixel`). The
// games work a point's place out as a float and send it to the drawing hardware as a whole pixel, rounded down: the
// corner lies somewhere in that pixel, and at four or eight times the resolution it jumps by four or eight pixels
// from one picture to the next where it should move by one (the user, 28 November 2026: objects at the roadside
// that wobble, "wie man es von PlayStation kennt"). The float is still in the list of projected points (Cruis'n USA,
// Cruis'n World; Off Road Challenge overwrites it with the whole number: offroad_points keeps it). A corner whose
// float does not round down to the pixel that was sent keeps the pixel's middle.
bool MidVUnit::quad_points(const VQuad &q, float z[4], float *xy) const
{
	if (xy) for (int v = 0; v < 4; v++) { xy[v * 2] = float(int16_t(q.dma[2 + v * 2])) + 0.5f; xy[v * 2 + 1] = float(int16_t(q.dma[3 + v * 2])) + 0.5f; }
	if (m_offroad)
	{
		// Off Road Challenge (1.63: the loops at 1F80 and 1FC0): the projected points are x, y and the depth, three words
		// each, in the CPU's own RAM, and AR3 to AR6 point at the polygon's four when it is sent. The depth is an integer
		// (the index into the 1/z table; stored by every projection loop only with rom_patches.depth_points) or, from the
		// loop for small far objects (1DE0), a float.
		if (!rom_patches.depth_points) return false;
		// Three more places send polygons (1.63: 26F8, 274C, 27E2 - cut-out pictures, far and near): their points are in
		// a second list of the same three words each, in the game's RAM (its address at 0x11202: 17FC5 on in a race),
		// and AR3 to AR6 point there. (Not the halved ground of pieces_flush, whose points are pairs: two words apart.)
		int32_t px[4], py[4];
		float pz[4];
		bool copied = false;
		for (int k = 0; k < 4; k++)
		{
			const uint32_t a = m_cpu->reg(11 + k);
			const bool copy = a >= 0x10000u && a < 0x1FFFDu;
			if (!copy && (a < 0x809800u || a > 0x809FFDu)) return false;
			copied = copied || copy;
			px[k] = int32_t(ram_peek(a)); py[k] = int32_t(ram_peek(a + 1));
			if (!offroad_depth(ram_peek(a + 2), pz[k])) return false;
		}
		if (copied) for (int k = 1; k < 4; k++) if ((int32_t(m_cpu->reg(11 + k)) - int32_t(m_cpu->reg(11))) % 3 != 0) return false;
		for (int v = 0; v < 4; v++)
		{
			const int x = int16_t(q.dma[2 + v * 2]), y = int16_t(q.dma[3 + v * 2]);
			// (corner v is point v; two corners of a thin polygon lie in one pixel, and the first found would be the
			// same point for both)
			int best = px[v] == x && py[v] == y ? v : -1;
			for (int k = 0; k < 4 && best < 0; k++) if (px[k] == x && py[k] == y) best = k;
			if (best < 0) return false;
			z[v] = pz[best];
			if (xy && m_or_fx.size() >= 0x1000)
			{
				const int at = offroad_slot(m_cpu->reg(11 + best));
				if (at >= 0 && std::floor(m_or_fx[size_t(at)]) == float(x) && std::floor(m_or_fy[size_t(at)]) == float(y)) { xy[v * 2] = m_or_fx[size_t(at)]; xy[v * 2 + 1] = m_or_fy[size_t(at)]; }
			}
		}
		return true;
	}
	const uint32_t list = m_cpu->reg(17);
	if (const uint32_t ar0 = m_cpu->reg(8); ar0 >= 0x809800u && ar0 < 0x80A000u)
	{
		// A polygon the game has cut at the edge of what the camera sees (the road under the car, a wall beside it: AR0
		// is the clip buffer, see quad_tag). Its corners - the old ones and those where the cut fell - are in the same
		// list of projected points, behind the object's own, but the index registers no longer name them: each corner is
		// looked up by its place on the screen. These are the polygons nearest to the camera, where a texture without
		// its depth is bent the most (the user, 28 November 2026: "so 'ne Art Warping, wie man es von PlayStation kennt").
		if (list < 0x809800u || list >= 0x80A000u) return false;
		const int count = int(std::min<uint32_t>(256u, (0x80A000u - list) / 3));
		int found = 0;
		bool have[4] = {false, false, false, false};
		for (int k = 0; k < count && found < 4; k++)
		{
			const float fx = float(c3x_to_double(ram_peek(list + 3 * k))), fy = float(c3x_to_double(ram_peek(list + 3 * k + 1)));
			if (!(std::fabs(fx) < 32768.0f) || !(std::fabs(fy) < 32768.0f)) continue;
			const float x = std::floor(fx), y = std::floor(fy);
			for (int v = 0; v < 4; v++)
			{
				if (have[v] || x != float(int16_t(q.dma[2 + v * 2])) || y != float(int16_t(q.dma[3 + v * 2]))) continue;
				const float fz = float(c3x_to_double(ram_peek(list + 3 * k + 2)));
				if (!(fz > -1024.0f) || !(fz < 1e7f)) break;
				z[v] = eff_depth(fz); have[v] = true; found++;
				if (xy) { xy[v * 2] = fx; xy[v * 2 + 1] = fy; }
				break;   // (one point, one corner: a second corner in the same pixel is the next point that lies there)
			}
		}
		// (...or the same point again: a triangle is sent with one corner twice)
		for (int v = 0; v < 4 && found < 4; v++)
		{
			if (have[v]) continue;
			for (int o = 0; o < 4 && !have[v]; o++)
				if (have[o] && q.dma[2 + o * 2] == q.dma[2 + v * 2] && q.dma[3 + o * 2] == q.dma[3 + v * 2])
				{
					z[v] = z[o]; have[v] = true; found++;
					if (xy) { xy[v * 2] = xy[o * 2]; xy[v * 2 + 1] = xy[o * 2 + 1]; }
				}
		}
		return found == 4;
	}
	const uint32_t idx[4] = {m_cpu->reg(12), m_cpu->reg(13), m_cpu->reg(10), m_cpu->reg(11)};
	float px[4], py[4], pz[4];
	for (int k = 0; k < 4; k++)
	{
		if (idx[k] > 3 * 1024) return false;
		const uint32_t wx = ram_peek(list + idx[k]), wy = ram_peek(list + idx[k] + 1), wz = ram_peek(list + idx[k] + 2);
		if (wx == 0xDEADBEEFu || wy == 0xDEADBEEFu || wz == 0xDEADBEEFu) return false;
		px[k] = float(c3x_to_double(wx)); py[k] = float(c3x_to_double(wy)); pz[k] = float(c3x_to_double(wz));
		if (!(pz[k] > -1024.0f) || !(pz[k] < 1e7f)) return false;
		pz[k] = eff_depth(pz[k]);
	}
	for (int v = 0; v < 4; v++)
	{
		const float x = float(int16_t(q.dma[2 + v * 2])), y = float(int16_t(q.dma[3 + v * 2]));
		// (the corner that rounds down to the pixel sent; a polygon a pixel wide has two within one pixel of it, and
		// until 29 November 2026 the first of those was taken - the depth of the wrong corner)
		// Corner v is point v. (Two corners of a thin polygon lie in one pixel: the first found was the same point for
		// both, and with exact corners the polygon was a line - the sky showed between the far strips of the road.)
		int best = std::floor(px[v]) == x && std::floor(py[v]) == y ? v : -1;
		for (int k = 0; k < 4 && best < 0; k++) if (std::floor(px[k]) == x && std::floor(py[k]) == y) best = k;
		const bool same = best >= 0;
		for (int k = 0; k < 4 && best < 0; k++)
			if (std::fabs(std::floor(px[k]) - x) <= 1.0f && std::fabs(std::floor(py[k]) - y) <= 1.0f) best = k;
		if (best < 0) return false;
		z[v] = pz[best];
		if (xy && same) { xy[v * 2] = px[best]; xy[v * 2 + 1] = py[best]; }
	}
	return true;
}

// Off Road Challenge: the ground right in front of the camera (the user, 28 November 2026: "wie sich unter einem die
// Texturen auf einmal aendern"). A polygon of the ground with a corner beside or behind the camera - thousands of
// pixels off the screen - is not sent as it is: the game halves it again and again ON THE SCREEN, each edge at its
// middle, the new corner taking the middle of the two places in the texture, and sends the parts that touch the
// picture (1.63: from 29A2). That is the hardware's even stepping through the texture, in pieces: the texture lay
// stretched over the near ground, and differently with every picture as the far corner moved. The pieces' points are
// places on the screen alone - pairs, one after the other in the game's RAM, which is how a piece is known - with no
// depth.
// The depth is put back. A piece's corner is one of three kinds:
//  - a corner the polygon already had: it is among the object's projected points (in the CPU's own RAM) with its depth;
//  - a point on an edge that starts at such a corner, a half, a quarter ... of the way to the edge's other end: that
//    end is corner + 2, 4, 8, 16 times the way to the point, and is among the projected points too. The point's
//    place in the texture is that fraction of the way, so on the polygon in space it lies at that fraction, and its
//    depth is that fraction between the two ends' depths;
//  - the middle of two points whose depth is known: the middle of their depths; or the fourth corner of a piece
//    whose three others are known: the depth that goes evenly with the place in the texture.
// With a depth at every corner the renderer steps through the texture as it lies on the polygon (GpuQuad::zp), and
// pieces that meet in a corner have the same depth there: no seam. The places on the screen and in the texture are
// left as the game made them.
void MidVUnit::pieces_flush()
{
	if (m_piece_quads.empty()) return;
	std::vector<PiecePoint> &P = m_piece_pts;
	const size_t n = P.size();
	for (size_t i = 0; i < n; i++)
	{
		if (P[i].known) continue;
		for (size_t a = 0; a < n && !P[i].known; a++)
		{
			if (P[a].known != 1) continue;
			for (int f = 2; f <= 16 && !P[i].known; f *= 2)
			{
				const int tx = P[a].x + f * (P[i].x - P[a].x), ty = P[a].y + f * (P[i].y - P[a].y), tol = f;
				for (const PieceCand &c : m_piece_cand)
					if (std::abs(c.x - tx) <= tol && std::abs(c.y - ty) <= tol)
					{
						P[i].z = P[a].z + (c.z - P[a].z) / float(f); P[i].known = 2;
						// (subpixel: the same fraction of the way between the two exact places, if it is in the pixel the game sent)
						if (P[a].exact && c.exact)
						{
							const float ex = P[a].fx + (c.fx - P[a].fx) / float(f), ey = P[a].fy + (c.fy - P[a].fy) / float(f);
							if (std::fabs(ex - (float(P[i].x) + 0.5f)) <= 1.0f && std::fabs(ey - (float(P[i].y) + 0.5f)) <= 1.0f) { P[i].fx = ex; P[i].fy = ey; P[i].exact = true; }
						}
						break;
					}
			}
		}
	}
	for (int pass = 0; pass < 4; pass++)
	{
		bool more = false;
		for (size_t i = 0; i < n; i++)
		{
			if (P[i].known) continue;
			for (size_t a = 0; a < n && !P[i].known; a++)
				for (size_t b = a + 1; b < n && !P[i].known; b++)
				{
					if (!P[a].known || !P[b].known) continue;
					if (std::abs(P[a].x + P[b].x - 2 * P[i].x) > 1 || std::abs(P[a].y + P[b].y - 2 * P[i].y) > 1 || std::abs(int(P[a].u) + P[b].u - 2 * P[i].u) > 1 || std::abs(int(P[a].v) + P[b].v - 2 * P[i].v) > 1) continue;
					P[i].z = 0.5f * (P[a].z + P[b].z); P[i].known = 3; more = true;
					if (P[a].exact && P[b].exact) { P[i].fx = 0.5f * (P[a].fx + P[b].fx); P[i].fy = 0.5f * (P[a].fy + P[b].fy); P[i].exact = true; }
				}
		}
		if (!more) break;
	}
	for (const uint32_t at : m_piece_quads)
	{
		if (at >= m_gq.size()) continue;
		GpuQuad &g = m_gq[at];
		int idx[4], unknown = 0, last = -1;
		bool all = true;
		for (int k = 0; k < 4 && all; k++)
		{
			// (the corner as it came: g.p is shifted by the wide picture's margin and to the pixel's middle)
			const int x = int(std::floor(g.p[k * 2])) - m_wide, y = int(std::floor(g.p[k * 2 + 1])), u = int(g.t[k * 2]), v = int(g.t[k * 2 + 1]);
			idx[k] = -1;
			for (size_t i = 0; i < n && idx[k] < 0; i++) if (P[i].x == x && P[i].y == y && P[i].u == u && P[i].v == v) idx[k] = int(i);
			all = idx[k] >= 0;
			if (all && !P[size_t(idx[k])].known) { unknown++; last = k; }
		}
		// (subpixel: the corners whose exact place is known lie there; `all`: every corner is one of the points)
		if (all) for (int k = 0; k < 4; k++) if (const PiecePoint &c = P[size_t(idx[k])]; c.exact) { g.p[k * 2] = c.fx + float(m_wide); g.p[k * 2 + 1] = c.fy; m_sub_corners += subpixel_log; }
		if (!all || unknown > 1) continue;
		m_sub_exact += subpixel_log;   // (counted as not found when it came, see gpu_add_quad)
		float z[4];
		for (int k = 0; k < 4; k++) z[k] = P[size_t(idx[k])].z;
		if (unknown == 1)
		{
			// (depth = a * u + b * v + c through the three others)
			const PiecePoint &p0 = P[size_t(idx[(last + 1) & 3])], &p1 = P[size_t(idx[(last + 2) & 3])], &p2 = P[size_t(idx[(last + 3) & 3])], &m = P[size_t(idx[last])];
			const float u1 = float(p1.u) - p0.u, v1 = float(p1.v) - p0.v, u2 = float(p2.u) - p0.u, v2 = float(p2.v) - p0.v, det = u1 * v2 - u2 * v1;
			if (std::fabs(det) < 16.0f) continue;
			const float a = ((p1.z - p0.z) * v2 - (p2.z - p0.z) * v1) / det, b = (u1 * (p2.z - p0.z) - u2 * (p1.z - p0.z)) / det;
			z[last] = p0.z + a * (float(m.u) - p0.u) + b * (float(m.v) - p0.v);
			// (...and it lies between them, or nearly: a place in the texture outside the three says nothing)
			const float lo = std::min(p0.z, std::min(p1.z, p2.z)), hi = std::max(p0.z, std::max(p1.z, p2.z));
			if (z[last] < lo - (hi - lo) || z[last] > hi + (hi - lo)) continue;
		}
		float e[4], nearest = 1e30f;
		for (int k = 0; k < 4; k++) { e[k] = offroad_eff(std::max(z[k], -1400.0f)); nearest = std::min(nearest, e[k]); }
		for (int k = 0; k < 4; k++) g.zp[k] = nearest / e[k];
		if (at < m_gq_z.size()) for (int k = 0; k < 4; k++) m_gq_z[at][size_t(k)] = e[k];
	}
	m_piece_quads.clear();
	m_piece_pts.clear();
	m_piece_cand.clear();
}

void MidVUnit::gpu_add_quad(const VQuad &q)
{
	// the game's shadows are flat dithered quads; in modern mode they become a soft blended pass
	const bool is2d = writer_is_2d();
	const bool is_shadow = (q.dma[0] & 0x2000) != 0 && !is2d;   // dithered boxes of the 2D routine are HUD panels, not shadows
	if (is_shadow && m_shadow_mode == 2)
		return;
	// The dithered boxes of the 2D routine are the HUD's panels (behind the elapsed time, the course map): a checkerboard of
	// the box's colour, like the shadows. With modern shadows they go the same way and darken what is behind them evenly;
	// with the shadows switched off they stay (they are not shadows).
	const bool panel = (q.dma[0] & 0x2000) != 0 && is2d && (q.dma[0] & 0x300) != 0x100;
	const bool modern = (is_shadow || panel) && m_shadow_mode == 1;
	if (!m_gseg.empty() && q.page != m_gq_page)
		gpu_flush_quads();
	m_gq_page = q.page;

	const uint16_t *d = q.dma;
	GpuQuad g{};
	float vx[4], vy[4];
	for (int i = 0; i < 4; i++)
	{
		vx[i] = float(int16_t(d[2 + i * 2]));
		vy[i] = float(int16_t(d[3 + i * 2]));
		g.p[i * 2] = vx[i];
		g.p[i * 2 + 1] = vy[i];
		g.t[i * 2] = float(d[10 + i] & 0xff) + 0.5f;
		g.t[i * 2 + 1] = float(d[10 + i] >> 8) + 0.5f;
	}

	// hardware model: vertices are pixel centres; "right"/"bottom" points get a 0.001 nudge so that
	// their edge pixels are included (same rule as the reference rasterizer)
	for (int i = 0; i < 4; i++) { g.p[i * 2] += 0.5f; g.p[i * 2 + 1] += 0.5f; }
	// (subpixel: the corners where the game computed them; the nudges are for corners on pixel centres)
	bool exact = false;
	if (subpixel && !is2d && !modern)
	{
		float z[4], xy[8];
		exact = quad_points(q, z, xy);
		if (exact) for (int i = 0; i < 8; i++) g.p[i] = xy[i];
		if (subpixel_log)
		{
			// (tests, --subpixel-log 1) How many of the polygons the 3D routines send have their exact corners. Apart: the
			// rectangles that stand upright on the screen and have no depth - the tiles of the sky and what this program
			// lays under them in the margins of a wide picture (world_backdrop): they are no polygons of the 3D world.
			bool upright = !exact;
			for (int i = 0; i < 4 && upright; i++) upright = (vx[i] == vx[0] || vx[i] == vx[2]) && (vy[i] == vy[0] || vy[i] == vy[2]) && vx[0] != vx[2] && vy[0] != vy[2];
			m_sub_all++; m_sub_exact += exact; m_sub_backdrop += upright;
			if (exact) for (int i = 0; i < 4; i++) m_sub_corners += xy[i * 2] != vx[i] + 0.5f || xy[i * 2 + 1] != vy[i] + 0.5f;
			if (m_frame_count >= m_sub_frame + 300)
			{
				const uint64_t world = m_sub_all - m_sub_backdrop;
				fprintf(stderr, "SUBPIXEL f%llu polygons of the 3D world %llu, found in the game's points %llu (%.2f %%), corners at their exact place %.2f %% of all; backdrop rectangles %llu%c", (unsigned long long)m_frame_count,
				        (unsigned long long)world, (unsigned long long)m_sub_exact, world ? 100.0 * double(m_sub_exact) / double(world) : 0.0, world ? 25.0 * double(m_sub_corners) / double(world) : 0.0, (unsigned long long)m_sub_backdrop, 10);
				m_sub_frame = m_frame_count; m_sub_all = m_sub_exact = m_sub_backdrop = m_sub_corners = 0;
			}
		}
	}
	uint8_t rmask = 0, bmask = 0, eqmask = 0;
	for (int vn = 0; vn < 4; vn++)
	{
		int nx = (vn + 1) & 3;
		if (vy[nx] == vy[vn] && vx[nx] == vx[vn]) eqmask |= 1 << vn;
		if (vy[nx] > vy[vn] || (vy[nx] == vy[vn] && vx[nx] < vx[vn])) rmask |= 1 << vn;
		if (vx[nx] < vx[vn] || (vx[nx] == vx[vn] && vy[nx] < vy[vn])) bmask |= 1 << vn;
	}
	if (eqmask != 0x0f && !exact)
		for (int vn = 0; vn < 4; vn++)
		{
			int eff = vn;
			while (eqmask & (1 << eff)) eff = (eff + 1) & 3;
			if (rmask & (1 << eff)) g.p[vn * 2] += 0.001f;
			if (bmask & (1 << eff)) g.p[vn * 2 + 1] += 0.001f;
		}
	if (m_wide)
	{
		// the page is wider than the arcade's 512 px: game x 0 sits m_wide pixels in. A flat full-screen fill (the per-frame clear)
		// is stretched over the whole page instead so that the margins are cleared too.
		float minx = std::min(std::min(vx[0], vx[1]), std::min(vx[2], vx[3])), maxx = std::max(std::max(vx[0], vx[1]), std::max(vx[2], vx[3]));
		float miny = std::min(std::min(vy[0], vy[1]), std::min(vy[2], vy[3])), maxy = std::max(std::max(vy[0], vy[1]), std::max(vy[2], vy[3]));
		bool flat = (d[0] & 0x300) != 0x100 || (d[0] & 0xc00) == 0x400;
		bool full = flat && minx <= 0 && maxx >= 511 && miny <= 0 && maxy >= 399;
		// HUD placement: 2D elements of a race are moved towards the screen edges by their third of the picture
		float shift = float(m_wide);
		if (is2d && m_text_on && !full) shift = m_text_shift;   // a letter of a text string: the string is placed as a whole (text_begin)
		else if (is2d && m_hud_spread > 0 && hud_shown() && !full)
		{
			// only the HUD's corners move: the top and bottom bands and the course map at the right edge. Whatever is drawn in
			// the middle band (track names, banners, results) stays where it is, in one piece.
			const float cx = (minx + maxx) * 0.5f, cy = (miny + maxy) * 0.5f;
			// (Off Road Challenge: the course map in the lower left corner begins at y = 256, and nothing else is drawn there)
			const bool band = cy < float(kHudTop) || cy >= float(kHudBottom) || (m_offroad && cy >= 250.0f && cx < 118.0f);
			const bool map = cx > 420 && cy < 215 && maxx - minx < 90;
			// Cruis'n World writes its texts glyph by glyph through this routine (no string hook as in USA), also the stunt
			// bonus line in the bottom band ("JUMBO FLIP BONUS 1 SEC", arcade x 123 to 390): placed by thirds it was torn into
			// three pieces. There the corners are only as wide as the HUD itself (speed and clock end at x = 114, rank and
			// rev counter begin at 422), and a glyph that continues the row of the one before it goes where that one went.
			// Off Road Challenge: rank, lap times and course map end at x = 111, clock, nitro bottles and rev counter begin at
			// 402. The sky's pictures come from the same routine (256 px squares): they are no part of the HUD.
			const float lo = m_world || m_offroad ? 118.0f : 171.0f, hi = m_world || m_offroad ? 400.0f : 341.0f;
			const bool sky = m_offroad && maxx - minx > 200 && maxy - miny > 200;
			if (sky) {}
			else if (band && cx < lo) shift = float(m_wide) * (1.0f - m_hud_spread);
			else if ((band && cx > hi) || (map && cx > 341)) shift = float(m_wide) * (1.0f + m_hud_spread);
			if (m_world && band && maxx - minx < 40)
			{
				if (m_run_frame == m_frame_count && std::fabs(miny - m_run_y0) <= 3.0f && std::fabs(maxy - m_run_y1) <= 3.0f && minx >= m_run_x0 - 4.0f && minx <= m_run_x1 + 14.0f)
					shift = m_run_shift;
				m_run_frame = m_frame_count; m_run_y0 = miny; m_run_y1 = maxy; m_run_x0 = minx; m_run_x1 = maxx; m_run_shift = shift;
			}
		}
		for (int i = 0; i < 4; i++)
		{
			float &x = g.p[i * 2];
			if (full) x = vx[i] <= 0 ? 0.5f : x + float(2 * m_wide);
			else x += shift;
		}
	}
	// (subpixel: the backdrop between its whole pixels, see world_backdrop_shift; not what this program lays under it)
	// (a corner on the picture's bottom edge stays there)
	if ((m_bd_dx != 0.0f || m_bd_dy != 0.0f) && !m_gnd_fill) for (int i = 0; i < 4; i++) { g.p[i * 2] += m_bd_dx; if (vy[i] < 400.0f) g.p[i * 2 + 1] += m_bd_dy; }
	if (!m_gnd_fill) for (int i = 0; i < 8; i++) g.p[i] += m_bd_corner[i];   // (offroad_sky_shift, usa_backdrop_shift: each corner by its own)
	g.flags = d[0];
	g.pixdata = d[1];
	// A HUD picture can have the checkerboard in itself: every other texel dark, the others see-through (Off Road
	// Challenge's speed and gear displays). With modern shadows the renderer draws such a part as an even darkening, like
	// the dithered panels above: the board's colour at half strength over what is behind (bit 16 of the texture base
	// tells the renderer that the picture has one: kQuadFrag, and the backends' draw()).
	const uint32_t board = is2d && m_shadow_mode == 1 && (d[0] & 0x300) == 0x100 && (d[0] & 0xc00) == 0x800 ? board_picture(d) : 0u;
	g.texbase = d[14];
	g.edge = 0;
	if (texrepl.active() && (d[0] & 0x300) == 0x100 && (d[0] & 0xc00) != 0x400)
		texrepl.lookup(d, m_textureram.data(), m_palette_rgb.data(), m_tex_gen, &g);   // (fills edge and the high half of texbase)
	g.texbase |= board;
	uint32_t clo = 0, chi = 0, clo2 = 0, chi2 = 0;
	if (clean_cutouts && !modern && cutout_clip(d, clo, chi, is2d, clo2, chi2)) { g.flags |= clo << 16; g.pixdata |= chi << 16; }
	if (m_world && m_wide && !is2d && !m_gnd_fill && (d[0] & 0x2f00) == 0x0100 && d[14] < 0x4000)
	{
		// (a ground polygon: opaque, textured, below the horizon, beside the road)
		float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f; int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
		for (int i = 0; i < 4; i++)
		{
			x0 = std::min(x0, vx[i]); x1 = std::max(x1, vx[i]); y0 = std::min(y0, vy[i]); y1 = std::max(y1, vy[i]);
			u0 = std::min(u0, d[10 + i] & 0xff); u1 = std::max(u1, d[10 + i] & 0xff); v0 = std::min(v0, d[10 + i] >> 8); v1 = std::max(v1, d[10 + i] >> 8);
		}
		const float cx = (x0 + x1) * 0.5f;
		const long area = long(std::min(x1, 700.0f) - std::max(x0, -190.0f)) * long(std::min(y1, 400.0f) - std::max(y0, 0.0f));
		if (y0 >= 215.0f && (cx < 150.0f || cx > 362.0f) && area > m_gnd_now.area / 6)
		{
			int idx[9], rgb[9][3], mean[3] = {0, 0, 0};
			for (int k = 0; k < 9; k++)
			{
				const int u = u0 + (u1 - u0) * (1 + 2 * (k % 3)) / 6, v = v0 + (v1 - v0) * (1 + 2 * (k / 3)) / 6;
				const size_t lin = (size_t(d[14]) * 256 + size_t(v & 255) * 256 + size_t(u)) & 0x3fffff;
				idx[k] = lin < m_textureram.size() ? m_textureram[lin] : 0;
				const uint32_t c = m_palette_rgb[(d[1] + idx[k]) & 0x7fffu];
				rgb[k][0] = int((c >> 16) & 0xff); rgb[k][1] = int((c >> 8) & 0xff); rgb[k][2] = int(c & 0xff);
				for (int j = 0; j < 3; j++) mean[j] += rgb[k][j];
			}
			int best = 0, bestd = 1 << 30;
			for (int k = 0; k < 9; k++)
			{
				const int e = std::abs(rgb[k][0] * 9 - mean[0]) + std::abs(rgb[k][1] * 9 - mean[1]) + std::abs(rgb[k][2] * 9 - mean[2]);
				if (e < bestd) { bestd = e; best = k; }
			}
			// (the road is beside the middle too in a bend: a grey polygon counts a sixth of a coloured one - grass, sand and
			// fields have a colour, asphalt has none)
			const int sat = std::max(rgb[best][0], std::max(rgb[best][1], rgb[best][2])) - std::min(rgb[best][0], std::min(rgb[best][1], rgb[best][2]));
			const long score = sat < 28 ? area / 6 : area;
			if (score > m_gnd_now.area)
			{
				m_gnd_now.area = score; m_gnd_now.pix = d[1]; m_gnd_now.idx = uint16_t(idx[best]);
				m_gnd_now.tex = d[14]; m_gnd_now.u0 = u0; m_gnd_now.u1 = u1; m_gnd_now.v0 = v0; m_gnd_now.v1 = v1;
				for (int j = 0; j < 3; j++) m_gnd_now.rgb[j] = rgb[best][j];
			}
		}
	}
	uint32_t obj = 0;
	int kind = modern ? 1 : (car_depth && car_quad_z(q, g.zp, obj)) ? 2 : 0;
	std::array<float, 4> depth{0.0f, 0.0f, 0.0f, 0.0f};   // (scene_depth: the corners' depth as it is, see m_gq_z)
	if (kind == 0 && !is2d && (perspective || distance_fade || scene_depth))
	{
		// the polygon's depth for the renderer (GpuQuad::zp): the texture's perspective, and the fade over the last part
		// of what the game draws
		float z[4];
		const bool have = quad_z(q, z);
		if (have) for (int k = 0; k < 4; k++) depth[size_t(k)] = z[k];
		// scene_depth: a car whose parts are not sorted by their depth (car_depth off; Off Road Challenge's trucks, whose
		// wheels are objects of their own) stays in the order it is painted in, as a run of its own that is tested
		// against the ground and the scenery painted before it (gpu_flush_quads). Not the player's truck.
		if (have && scene_depth)
		{
			uint32_t car = 0;
			float zc[4];
			if (m_offroad) { car = ram_peek(m_cpu->reg(20)); if (car >= 0x10039u && car < 0x10200u) { kind = 3; obj = car; } }
			else if (car_quad_z(q, zc, car)) { kind = 3; obj = car; }
		}
		if (have && (perspective || distance_fade))
		{
			const float nearest = std::min(std::min(z[0], z[1]), std::min(z[2], z[3])), limit = depth_far();
			float alpha = 1.0f;
			// (the fade costs no draw distance: the game draws distance_fade_band beyond what is set - main_win.cpp -
			// and only that last part fades; with the original distance there is no such part and nothing fades)
			const float band = distance_fade ? distance_fade_band : 0.0f;
			if (band > 0 && limit > 0) alpha = std::clamp((limit - nearest) / (limit * band), 0.0f, 1.0f);
			// Off Road Challenge: by the object, not by the polygon. What stands at its limit is large - the mountains
			// beside the track - and an object is drawn whole as soon as its nearest point is inside: faded polygon by
			// polygon, the far half of a mountain was gone and the rest patchy. The object's depth (1.63: word 0xB of
			// the object's place, which RAM 0x1120C points at) less its radius (0x1B70C) is that nearest point; all of
			// the object's polygons get the same fade.
			if (band > 0 && limit > 0 && m_rom_version == "offroad-1.63")
			{
				const uint32_t place = m_ram0[0x1120C];
				const float depth = float(c3x_to_double(ram_peek(place + 0xB))), radius = float(c3x_to_double(m_ram0[0x1B70C]));
				alpha = 1.0f;
				if (depth > 0.0f && depth < 1e7f && radius >= 0.0f && radius < 1e6f) alpha = std::clamp((limit - (depth - radius)) / (limit * band), 0.0f, 1.0f);
			}
			if (alpha < 0.04f) return;
			for (int k = 0; k < 4; k++) g.zp[k] = (perspective ? nearest / z[k] : 1.0f) * alpha;
		}
	}
	if (m_offroad && perspective && rom_patches.depth_points)
	{
		const uint32_t a3 = m_cpu->reg(11);
		if (kind == 0 && !is2d && g.zp[0] <= 0.0f && (d[0] & 0x300) == 0x100 && a3 < 0x100000u && m_cpu->reg(12) == a3 + 2 && m_cpu->reg(13) == a3 + 4 && m_cpu->reg(14) == a3 + 6)
		{
			// (a piece of a halved polygon of the ground: collected with the others of its picture, see pieces_flush)
			if (!m_piece_quads.empty() && (m_piece_key[0] != d[0] || m_piece_key[1] != d[1] || m_piece_key[2] != d[14] || m_piece_pts.size() > 96)) pieces_flush();
			m_piece_key[0] = d[0]; m_piece_key[1] = d[1]; m_piece_key[2] = d[14];
			if (m_piece_quads.empty())
			{
				// (the object's projected points: x, y and the depth - whatever reads as such)
				m_piece_cand.clear();
				for (uint32_t a = 0; a + 2 < 0x800u; a++)
				{
					const int32_t x = int32_t(m_iram[a]), y = int32_t(m_iram[a + 1]);
					float z = 0;
					if (x > -16384 && x < 16384 && y > -16384 && y < 16384 && offroad_raw(m_iram[a + 2], z))
					{
						PieceCand c{x, y, z, 0.0f, 0.0f, false};
						// (subpixel: its exact place, if this is a projected point's first word)
						if (subpixel && m_or_fx.size() >= 0x1000 && std::floor(m_or_fx[a]) == float(x) && std::floor(m_or_fy[a]) == float(y)) { c.fx = m_or_fx[a]; c.fy = m_or_fy[a]; c.exact = true; }
						m_piece_cand.push_back(c);
					}
				}
			}
			for (int k = 0; k < 4; k++)
			{
				PiecePoint v{int16_t(d[2 + k * 2]), int16_t(d[3 + k * 2]), uint8_t(d[10 + k] & 0xff), uint8_t(d[10 + k] >> 8), 0.0f, 0};
				bool have = false;
				for (const PiecePoint &p : m_piece_pts) if (p.x == v.x && p.y == v.y && p.u == v.u && p.v == v.v) { have = true; break; }
				if (have) continue;
				for (const PieceCand &c : m_piece_cand) if (c.x == v.x && c.y == v.y) { v.z = c.z; v.known = 1; v.fx = c.fx; v.fy = c.fy; v.exact = c.exact; break; }
				m_piece_pts.push_back(v);
			}
			m_piece_quads.push_back(uint32_t(m_gq.size()));
		}
		else pieces_flush();
	}
	std::vector<GpuQuad> &dst = kind == 1 ? m_gs : kind == 2 ? m_gz : m_gq;
	if (m_gseg.empty() || m_gseg.back().kind != kind || (kind >= 2 && m_gseg.back().obj != obj)) m_gseg.push_back({kind, int(dst.size()), 0, obj});
	m_gseg.back().count++;
	dst.push_back(g);
	if (scene_depth && (kind == 0 || kind == 3)) { m_gq_z.resize(m_gq.size() - 1, {0.0f, 0.0f, 0.0f, 0.0f}); m_gq_z.push_back(depth); }
	if (chi2)
	{   // (a HUD picture with a stray texel in its corner: the second box, see cutout_clip)
		GpuQuad g2 = g;
		g2.flags = (g.flags & 0xffffu) | clo2 << 16; g2.pixdata = (g.pixdata & 0xffffu) | chi2 << 16;
		m_gseg.back().count++;
		dst.push_back(g2);
		if (scene_depth && (kind == 0 || kind == 3)) m_gq_z.push_back(depth);
	}
	// (whose shadow it is: the car's object, as the cars' own quads have it)
	if (scene_depth && kind == 1)
	{
		m_gs_obj.resize(m_gs.size() - 1, 0u); m_gs_depth.resize(m_gs.size() - 1, 0.0f);
		float z[4], own = 0.0f;
		if (is_shadow && quad_z(q, z)) own = std::min(std::min(z[0], z[1]), std::min(z[2], z[3]));   // (dust: an object with a place of its own)
		m_gs_obj.push_back(is_shadow ? (m_offroad ? ram_peek(m_cpu->reg(20)) : m_cpu->reg(8)) : 0u);
		m_gs_depth.push_back(own);
	}
	if (interpolate) (kind == 1 ? m_gs_tag : kind == 2 ? m_gz_tag : m_gq_tag).push_back(quad_tag(q, is2d));
	if (interpolate && chi2) (kind == 1 ? m_gs_tag : kind == 2 ? m_gz_tag : m_gq_tag).push_back(quad_tag(q, is2d));   // (the second box's)
	if (m_gq.size() + m_gs.size() + m_gz.size() >= 16384)   // (more than any picture of the two games has: 4,300 in World)
		gpu_flush_quads();
}

void MidVUnit::ui_palette(int first, const uint32_t *rgb, int count)
{
	if (!m_gpu || first < 0 || count <= 0 || size_t(first + count) > m_palette_rgb.size()) return;
	if (!m_ui_active)
	{
		gpu_flush_quads();
		gpu_sync_state();
		m_ui_pal = m_palette_rgb;
		m_ui_active = true;
	}
	std::copy(rgb, rgb + count, m_ui_pal.begin() + first);
	m_gpu->upload_palette(m_ui_pal.data(), first, first + count - 1);
	m_ui_lo = std::min(m_ui_lo, first); m_ui_hi = std::max(m_ui_hi, first + count - 1);
}

void MidVUnit::ui_draw(const GpuQuad *quads, int count)
{
	if (!m_gpu || count <= 0) return;
	if (!m_ui_active) { gpu_flush_quads(); gpu_sync_state(); }
	std::vector<GpuQuad> q(quads, quads + count);
	for (GpuQuad &g : q)
		for (int i = 0; i < 4; i++) g.p[i * 2] += float(m_wide);
	m_gpu->draw(m_present_page, q.data(), count);
	m_gpu->latch(m_present_page, m_vis_h);
	m_display_dirty = true;
}

void MidVUnit::present_gpu()
{
	if (!m_gpu)
		return;
	PerfTimer pt(perf_feed_ms);
	m_gpu->present(m_vis_w, m_vis_h);
}

void MidVUnit::debug_ram_usage() const
{
	std::fprintf(stderr, "words ram0[BF]=%08X ram0[C3]=%08X ram1[BF]=%08X rom[BF]=%08X ram0[55]=%08X ram1[55]=%08X\n", m_ram0[0xBF], m_ram0[0xC3], m_ram1[0xBF], m_rom[0xBF], m_ram0[0x55], m_ram1[0x55]);
	for (auto &kv : m_pchist) if (kv.second > 40) std::fprintf(stderr, "PCHIST %06X00 %u\n", kv.first, kv.second);
	{
		const uint32_t pat[2] = {0x04E21F40u, 0x04E23A98u};
		auto scan = [&](const char *name, const std::vector<uint32_t> &v) {
			for (size_t i = 0; i + 4 <= v.size(); i++)
				if (v[i] == pat[0] || v[i] == pat[1]) std::fprintf(stderr, "pattern %08X in %s at 0x%zX\n", v[i], name, i);
		};
		scan("ram0", m_ram0); scan("ram1", m_ram1); scan("rom", m_rom);
		std::vector<uint32_t> ir(m_iram, m_iram + 0x800);
		scan("iram", ir);
	}
	for (int b = 0; b < 2; b++)
	{
		const std::vector<uint32_t> &r = b ? m_ram1 : m_ram0;
		size_t hi = 0, nz = 0;
		for (size_t i = 0; i < r.size(); i++) if (r[i]) { hi = i; nz++; }
		std::fprintf(stderr, "RAM%d: highest nonzero word 0x%zX, %zu nonzero of %zu\n", b, hi, nz, r.size());
	}
}

// A string of the game's text list is about to be drawn (hook in TEXT_OUTPUT), letter by letter. On a wide picture the
// placement is decided once for the whole string instead of per letter:
//  * A string that moves (the track names at the start and the end of a race, "NEXT RACE:", the banners) scrolls in from
//    outside the arcade's 512 pixels and parks out there again. The wide page shows that outside, so the way is stretched:
//    the string's distance from the middle is scaled so that "just off the arcade screen" becomes "just off the wide one".
//    The same goes for a string that lies outside altogether.
//  * With the HUD at the screen edges, a still string in the left or right third of the top or bottom rows goes to that edge
//    with the rest of the HUD (speed, elapsed time, gear). Per letter that tore apart every string reaching across two thirds.
//  * Everything else stays where the game puts it.
// The game adds the HUD's strings anew every frame, so a string is recognised by its text and row, not by its structure.
void MidVUnit::text_begin()
{
	auto rd = [&](uint32_t a) -> uint32_t {
		if (a < m_ram0.size()) return m_ram0[a];
		if (a >= 0x400000 && a - 0x400000 < m_ram1.size()) return m_ram1[a - 0x400000];
		if (a >= 0xC00000 && a - 0xC00000 < m_rom.size()) return m_rom[a - 0xC00000];
		return 0;
	};
	m_text_on = true;
	m_text_shift = float(m_wide);
	if (!m_wide || !world_shown()) return;   // menus are shown as the arcade's 4:3 picture: nothing to place
	const uint32_t t = m_cpu->reg(12);   // AR4: TEXT_PTR 1, TEXT_POSX 3, TEXT_HEIGHT 9, TEXT_ADDR 10 (font table: 4 words per character)
	const uint32_t str = rd(t + 1), posx = rd(t + 3), font = rd(t + 10);
	const int x0 = int32_t(m_cpu->reg(2)), y0 = int32_t(m_cpu->reg(3)), height = int32_t(rd(t + 9));
	// the same string in the same row, its anchor elsewhere than a frame ago: it is on the move. Once it stands still it is
	// placed like any other string (the HUD's numbers slide in with the HUD at the start and then belong to their corner).
	// (a string and its drop shadow are two entries of the same text in the same row, three pixels apart)
	TextSeen *e = nullptr;
	for (TextSeen &k : m_text_seen) if (k.str == str && k.y == y0 && k.posx == posx && m_frame_count - k.frame <= 8) { e = &k; break; }
	if (e) e->moving = false;
	else
	{
		for (TextSeen &k : m_text_seen) if (k.str == str && k.y == y0 && k.frame != m_frame_count && m_frame_count - k.frame <= 8) { e = &k; break; }
		if (e) e->moving = true;
		else { e = &m_text_seen[m_text_next]; m_text_next = (m_text_next + 1) % int(std::size(m_text_seen)); *e = TextSeen{}; e->str = str; e->y = y0; }
	}
	e->posx = posx; e->frame = m_frame_count;
	// width as STRLEN computes it: characters packed four to a word, low byte first
	int w = 0, last = 8;
	for (int n = 0; n < 80; n++)
	{
		const uint32_t ch = (rd(str + uint32_t(n / 4)) >> (8 * (n % 4))) & 0xff;
		if (ch == 0) break;
		if (ch != ' ')
		{
			const uint32_t ent = font + ((ch == '/' ? uint32_t('@') : ch) - '0') * 4, e0 = rd(ent);
			last = int(rd(ent + 2)) - int(rd(ent + 1)) + int(int16_t(e0 & 0xffff)) + int(e0 >> 16);
			if (last < 0 || last > 64) last = 8;
		}
		w += last;
	}
	const int x1 = x0 + w;
	const float mid = float(x0 + x1) * 0.5f;
	// Inside the arcade's 512 pixels a string is where the game puts it, moving or not, so nothing jumps when a string
	// that scrolled in comes to rest. Only the part of its way that lies outside is stretched: by the share of the string
	// that hangs over the edge, so that "just off the arcade screen" is "just off the wide picture".
	if (w > 0 && x0 < 0) m_text_shift -= float(m_wide) * std::clamp(float(-x0) / float(w), 0.0f, 1.0f);
	else if (w > 0 && x1 > 512) m_text_shift += float(m_wide) * std::clamp(float(x1 - 512) / float(w), 0.0f, 1.0f);
	if (m_hud_spread > 0 && hud_shown())
	{
		// HUD at the screen edges. In the race a still string in the left or right third of the top or bottom rows belongs
		// to that corner. After the finish line the HUD's strings keep their corner while they slide out, and whatever comes
		// new (the results) stays with the map in the middle.
		if ((m_ram0[0xC8F5] & 0xf) == 4)
		{
			const float cy = float(y0) + float(height) * 0.5f;
			e->place = 0;
			if (!e->moving && (cy < float(kHudTop) || cy >= float(kHudBottom)))
				e->place = (x1 <= 256 && mid < 171) ? -1 : (x0 >= 256 && mid > 341) ? 1 : 0;
			// The speed and the gear slide in with their panels at the start (4.5: from x -94 and 602 to their places) and
			// were drawn in the 4:3 picture on the way, beside panels already at the edges: a "0" and an "N" there for half a
			// second (the user, 12 December 2026). A narrow string (a number, the gear: at most 48 pixels) that moves in those
			// rows in the left or right third goes to its corner on the way as well; the track's name (200 pixels, through
			// the middle) does not.
			else if (e->moving && w > 0 && w <= 48 && (cy < float(kHudTop) || cy >= float(kHudBottom)))
				e->place = mid < 171 ? -1 : mid > 341 ? 1 : 0;
		}
		if (e->place < 0) m_text_shift = float(m_wide) * (1.0f - m_hud_spread);
		else if (e->place > 0) m_text_shift = float(m_wide) * (1.0f + m_hud_spread);
	}
}

// the race HUD is on screen: the race itself and the phases after the finish line (modes 5 and 7), so that the HUD does not jump
// back to the middle (leaving its pieces in the margins) when the race ends
bool MidVUnit::hud_shown() const
{
	if (m_offroad) return offroad_race_scene();   // a race and its end
	if (m_world) { const uint32_t fa = world_flags_addr(); return fa && ((m_ram0[fa - 1] == 4 && (m_ram0[fa] & 0xcu)) || (m_ram0[fa - 1] == 5 && (m_ram0[fa] & 0x2u))); }   // a race and its finish
	const uint32_t m = m_ram0[0xC8F5] & 0xf;
	return m == 4 || m == 5 || m == 7;
}

bool MidVUnit::in_race() const
{
	if (m_offroad) return offroad_mode() == 3 && offroad_race_scene();
	if (m_world) { const uint32_t fa = world_flags_addr(); return fa && m_ram0[fa - 1] == 4; }
	return (m_ram0[0xC8F5] & 0xf) == 4;   // _MODE == MGAME
}

// The 2D draw routine (rdma / _stuff_fpga in TOTALA.ASM) is the only writer that starts with
//   STI RS,($xxxx) / STI RE,($xxxx)
// A trigger comes from inside it; recognise it by searching back for that pair.
bool MidVUnit::writer_is_2d()
{
	uint32_t pc = m_cpu->pc();
	if (m_offroad) return pc >= m_or_2d_lo && pc < m_or_2d_hi;
	auto it = m_pc2d.find(pc);
	if (it != m_pc2d.end()) return it->second != 0;
	bool found = false;
	if (pc < m_ram0.size())
		for (uint32_t k = 1; k < 96 && k <= pc && !found; k++)
		{
			uint32_t a = pc - k;
			if ((m_ram0[a] & 0xffff0000u) == 0x15390000u && (m_ram0[a + 1] & 0xffff0000u) == 0x153A0000u) found = true;
		}
	m_pc2d[pc] = found ? 1 : 0;
	return found;
}

// ---------------------------------------------------------------------------------------
// Idle loop fast-forward.
//
// The game finishes its frame early and then spins until the video interrupt arrives:
//  (a) a plain wait on a frame counter:   LDI (X),R0 / CMPI (X),R0 / BEQ -2 / RETS
//  (b) ZSORTWT (OBJ.ASM): bubble-sorts the object list again and again until CLEARRDY is cleared by the interrupt.
// Once the list is sorted a pass changes nothing, so spinning on until the next time slice has no effect on the game state; the
// interpreter spent about 40% of its time there. Both loops are recognised by their instruction patterns, so a ROM version
// that does not contain them simply runs unchanged. Interrupts are only raised between time slices, which is where the skip ends.
// ---------------------------------------------------------------------------------------
// Off Road Challenge (1997). Another program than the two Cruis'n games (none of their routines is in it), so what the
// extensions need was found again, in revision 1.63:
//
// The mode word (0x1C0DC; found by comparing the RAM of fourteen moments of an attract cycle and of a game):
//   6 start-up, 0 the attract mode's logos and title, 1 its demo race, 7 the high score table,
//   2 the selection screens (truck, transmission, track, "prepare to race") and the continue screen with the speed shop,
//   3 a race from the countdown on, 4 its end ("race again", "time expired", game over).
// Mode 4 is also what follows the race on other screens: the entry of the initials and "game over" on the speed shop's
// screen. The player's step through a game is a second word (0x1BE1C: 1 to 0xB the selection screens, 0x10 the race from
// "prepare to race" to "time expired", 0xD the continue screen, 0xE game over): a race scene is on only while it is 0x10.
uint32_t MidVUnit::offroad_mode() const { return m_rom_version == "offroad-1.63" ? m_ram0[0x1C0DC] : ~0u; }
bool MidVUnit::offroad_race_scene() const { const uint32_t mode = offroad_mode(); return (mode == 3 || mode == 4) && m_ram0[0x1BE1C] == 0x10; }
bool MidVUnit::offroad_attract() const { const uint32_t mode = offroad_mode(); return mode == 0 || mode == 1 || mode == 6 || mode == 7; }
// The 3D world fills the picture in the demo race, the race and its end. The selection screens are 3D rooms too, but made
// for the 4:3 picture with a panel below them: they stay between the bars, like the screens after a race.
bool MidVUnit::offroad_shown() const { return offroad_mode() == 1 || offroad_race_scene(); }

void MidVUnit::setup_offroad_hooks()
{
	for (uint32_t &h : m_cpu->hook_pc) h = ~0u;
	m_cpu->on_hook = nullptr;
	m_ofree_addr = 0;
	m_wreck_addr = 0;
	m_activehi_addr = 0;
	m_or_2d_lo = m_or_2d_hi = 0;
	m_or_sky_n = 0;
	const auto &c = m_ram0;
	// The 2D routine: every sprite (HUD, texts, the pictures of the sky) is sent by one routine that copies 16 prepared
	// words to the drawing hardware (1.63: F280 LDI (busy),R0 / RETSNE / POP R1 / LDI (queue),AR1 / LDIU $98,DP /
	// F285 wait for the FIFO / fifteen "LDI *++AR2(1),R0 || STI R0,*AR1" / STI R0,*AR1 / BUD R1 / F299 LDI ($0083),R0:
	// the trigger). The 3D routines write their words one by one and trigger in line.
	for (uint32_t i = 0x20; i + 4 < 0x20000 && !m_or_2d_lo; i++)
		if (c[i] == 0x68200001u && c[i + 1] == 0x08200083u && c[i - 1] == 0x1540C100u && c[i - 2] == 0xDA00C112u && c[i - 15] == 0xDA00C112u)
		{
			m_or_2d_lo = i - 0x18;
			m_or_2d_hi = i + 4;
		}
	// Widescreen: the two routines that leave out what lies beside the picture, by the sphere around a model or a piece
	// of ground (1.63: 1C44 MPYF 1/z,R1 (the radius in pixels) / LDF x / MPYF 1/z,R0 / ADDF (half width),R0 /
	// 1C48 ADDF3 R0,R1,R3 / BLED out / SUBF3 R0,R1,R3 / LDF y / CMPF (width),R3 / BGED out; the same at 2582). There is
	// no free word for "ADDF margin,R1": a hook at the first test adds the margin to the radius. The tests for the
	// picture's top and bottom that follow get the larger radius too, which only keeps a little more.
	uint32_t reject[2] = {~0u, ~0u};
	if (rom_patches.wide_margin > 0 || wide_live)
		for (uint32_t i = 1, k = 0; i + 4 < 0x20000 && k < 2; i++)
			if ((c[i] & 0xffff0000u) == 0x01A00000u && c[i + 1] == 0x20830001u && (c[i + 2] & 0xffff0000u) == 0x6A280000u && c[i + 3] == 0x26830001u &&
			    (c[i - 1] & 0xffffff00u) == 0x0A404000u)
				reject[k++] = i + 1;
	m_cpu->hook_pc[0] = reject[0];
	m_cpu->hook_pc[1] = reject[1];
	// ...and the polygon routines, for what reaches over an edge: a polygon is left out when all four corners are left of
	// x = 0, read from their signs (1.63, nine routines: AND3 *AR4,*AR3,R0 / AND *AR5,R0 / AND *AR6,R0 / 203D BLTD out,
	// or LDI *AR3,R3 / BGTD on / ... / AND3 *AR5,*AR4,R0 / AND *AR6,R0 / 245F BLTD out). The right edge is a number in
	// RAM that rom_patches moves; the left one is the sign. A hook at the branch takes the negative flag back unless all
	// four corners are left of the margin as well (as in Cruis'n World's clipper).
	uint32_t left_n = 0;
	if (rom_patches.wide_margin > 0 || wide_live)
		for (uint32_t i = 2; i + 1 < 0x20000 && left_n < 12; i++)
			if ((c[i] & 0xffff0000u) == 0x6A270000u && c[i - 1] == 0x02C0C600u && (c[i - 2] == 0x02C0C500u || c[i - 2] == 0x21E0C5C4u))
				m_cpu->hook_pc[2 + left_n++] = i;
	// The waits. The program waits for the vertical interrupt in loops of two instructions on a word that only an
	// interrupt changes (1.63, ten places: DC42 LDI (x),R0 / BNE DC42, the main loop's; DC7A, 5DE9 ...). A third of a
	// time slice went into them: 312 million blocks in 4000 frames, four times Cruis'n World. Interrupts are raised
	// between time slices only, so while the word is set nothing can change before the slice ends: the rest of it is
	// skipped (as in the other games; idle_skip).
	uint32_t wait_n = 0;
	if (idle_skip && !std::getenv("NOIDLESKIP"))
		for (uint32_t i = 0; i + 1 < 0x20000 && 11 + wait_n < 21; i++)   // (21 to 23: the sky, below)
			if ((c[i] & 0xffff0000u) == 0x08200000u && c[i + 1] == 0x6A06FFFEu) m_cpu->hook_pc[11 + wait_n++] = i;
	// The scenery's window (offroad_window): the four places where the game has worked out for how many pieces of track
	// ahead of the player's and behind it the scenery is to be there, and takes off how many it has (1.63: 9B6C and 9BAE
	// SUBI (count),R4 - more are loaded; 9B8C and 9BCB SUBRI (count),R4 - the rest is dropped; each after LDINE / LDIEQ
	// 1,R4, which leaves one piece on the side the player is not driving to).
	uint32_t win[4] = {~0u, ~0u, ~0u, ~0u};
	if (rom_patches.draw_distance_pct > 100)
	{
		for (uint32_t i = 1; i < 0x20000; i++)
		{
			if (c[i - 1] == 0x53640001u && c[i] == 0x1824B4B9u) win[0] = i;
			if (c[i - 1] == 0x53640001u && c[i] == 0x19A4B4B9u) win[1] = i;
			if (c[i - 1] == 0x52E40001u && c[i] == 0x1824B4BCu) win[2] = i;
			if (c[i - 1] == 0x52E40001u && c[i] == 0x19A4B4BCu) win[3] = i;
		}
		if (win[0] == ~0u || win[1] == ~0u || win[2] == ~0u || win[3] == ~0u) win[0] = win[1] = win[2] = win[3] = ~0u;
	}
	for (int k = 0; k < 4; k++) m_cpu->hook_pc[27 + k] = win[k];
	// The drawing order of what stands on the ground. The pieces of ground are one list, sorted by their distance (the
	// square of it with the sign of the depth, an object's word 0xA: far, near, behind the camera). A truck, a cactus, a
	// banner is not in it: it has one or two anchors among them (its words 2 and 4 - for a truck a part of the road where
	// it is, and often a large piece of terrain of its stretch of track) and is put into the list behind the one with the
	// smaller number, every picture (1.63: 1ACC and 1B1A; the choice at 1B13 and 1B53: LDI *+AR1(A),R0 / CMPI *+AR0(A),R0
	// / BLE). An anchor behind the camera has a negative number and wins - which is right for the few thousand units the
	// game leaves it switched on there (off when the number plus the radius is at or below -16,384: 4,000 to 6,000 units
	// behind), and then the other anchor counts. With a wide picture or a longer draw distance the objects behind the
	// camera stay switched on for 60,000 units (rom_patches.cpp: a mountain in the margin was gone), and a truck whose
	// large anchor lay behind the camera was painted after it - after all the ground in front of the camera, through the
	// hill it had driven behind (the user, 28 and 29 November 2026: "hier siehst du das Auto durch den Berg durch", and
	// that the original does not do this; El Paso, 27 pictures in 580, a truck up to nine tenths over nearer ground).
	// Two things, both so that an object the game itself would have switched off is not an anchor:
	//  - a truck's anchors are chosen anew in every picture (1.63: E734..E75E): of the pieces of ground of its stretch of
	//    track whose sphere it stands in, the one with the smallest number (LDI *+AR2(A),R2 / E757 CMPI RC,R2 / BGE next).
	//    A hook there gives such an object the largest number there is;
	//  - at the two branches of the choice between two anchors (what stands still keeps the anchors it was given) such
	//    an object does not win against one that the game would have left on.
	uint32_t anchor[2] = {~0u, ~0u}, anchor_pick = ~0u;
	if (rom_patches.draw_distance_pct > 100 || rom_patches.wide_margin > 0 || wide_live)
	{
		for (uint32_t i = 2, k = 0; i + 3 < 0x20000 && k < 2; i++)
			if (c[i] == 0x04C0000Au && c[i - 1] == 0x0840010Au && (c[i + 1] & 0xffff0000u) == 0x6A080000u && (c[i + 2] & 0xffff0000u) == 0x6A200000u && c[i + 3] == 0x15490204u)
				anchor[k++] = i + 1;
		for (uint32_t i = 1; i + 2 < 0x20000 && anchor_pick == ~0u; i++)
			if (c[i] == 0x0482001Bu && c[i - 1] == 0x0842020Au && (c[i + 1] & 0xffff0000u) == 0x6A0A0000u && c[i + 2] == 0x081B0002u) anchor_pick = i;
	}
	m_cpu->hook_pc[24] = anchor_pick;
	m_cpu->hook_pc[25] = anchor[0];
	m_cpu->hook_pc[26] = anchor[1];
	// subpixel: the loops that project an object's points (offroad_points), a hook at each one's RPTB. Twelve are the
	// same but for what they do with the depth's index and for the register that holds the rotation (1.63: 1DA0, 1E20,
	// 1E40, 1E80, 1EC0, 1F00, 1F40, 2300, 2360, 25C0, 27A0 with AR7, 2840 with AR4: RPTB / LDI ARn,AR5 /
	// MPYF3 *AR1++(1),*AR5++(1),R2 ...; CMPI -$1000,IR0 keeps the index from below, CMPI (11A8),IR0 from above), the
	// thirteenth is for small far objects (1DE0: RPTB / MPYF3 R7,*AR1++(1),R0 / ADDF R4,R0). (The first version knew the
	// first eight: the cut-out pictures' points, from the later loops, stayed on whole pixels - 5 to 12 % of the corners.)
	for (int k = 0; k < kOffroadLoops; k++) { m_or_proj_pc[k] = ~0u; m_or_proj_kind[k] = 0; }
	if (subpixel)
	{
		m_or_fx.assign(0x1000, 0.0f); m_or_fy.assign(0x1000, 0.0f);
		for (uint32_t i = 0x100, k = 0; i + 3 < 0x20000 && k < uint32_t(kOffroadLoops); i++)
		{
			if ((c[i] >> 24) != 0x64) continue;
			const uint32_t end = c[i] & 0xffffffu;
			if (end <= i || end > i + 0x30) continue;
			if ((c[i + 1] & 0xfffffff8u) == 0x080D0008u && c[i + 2] == 0x24E22125u)
			{
				uint8_t kind = uint8_t((c[i + 1] & 0xfu) << 4);
				for (uint32_t j = i; j <= end; j++) { if (c[j] == 0x04F1F000u) kind |= 1; if (c[j] == 0x04B111A8u) kind |= 2; }
				m_or_proj_pc[k] = i; m_or_proj_kind[k++] = kind;
			}
			else if (c[i + 1] == 0x24C00721u && c[i + 2] == 0x01800004u) { m_or_proj_pc[k] = i; m_or_proj_kind[k++] = 4; }
			// ...and the one that projects single points of a model anew, by a list of their numbers and with a height
			// added to each (1.63: 2380 RPTB / LDI (120C),AR5 / LDI *AR3++(1),IR0: a truck's wheels on their springs)
			else if (c[i + 1] == 0x082D120Cu && c[i + 2] == 0x08512301u) { m_or_proj_pc[k] = i; m_or_proj_kind[k++] = 8; }
		}
	}
	for (int k = 0; k < kOffroadLoops; k++) m_cpu->hook_pc[32 + k] = m_or_proj_pc[k];
	// (tween: the routine that draws the 3D world - the one the first of these loops lies in; 1.63: 1BDB, called from
	// four places)
	m_tw_entry = ~0u;
	if (m_or_proj_pc[0] != ~0u)
	{
		uint32_t first = ~0u;
		for (int k = 0; k < kOffroadLoops; k++) first = std::min(first, m_or_proj_pc[k]);
		for (uint32_t e = first; e > 0x40 && e + 0x400 > first && m_tw_entry == ~0u; e--)
			for (uint32_t i = 0x40; i < 0x20000 && i < c.size(); i++) if (c[i] == (0x62000000u | e)) { m_tw_entry = e; break; }
	}
	tween_find();
	// ...and the sky (offroad_sky_shift): FLOAT (heading),R0 / MPYF (factor),R0 / FIX R0,R5 / LDI (x),AR2, and further on
	// FIX R0,R2 / SUBI $180,R5 / LDI $FF,R0
	m_or_sky_lo = m_or_sky_hi = 0; m_or_sky_fixx = m_or_sky_fixy = m_or_sky_roll = ~0u; m_or_sky_fx = m_or_sky_fy = 0.0f;
	m_or_sky_cos = 1.0; m_or_sky_sin = 0.0;
	if (subpixel)
	{
		for (uint32_t i = 0x100; i + 3 < 0x20000 && m_or_sky_fixx == ~0u; i++)
			if ((c[i] & 0xffff0000u) == 0x05A00000u && (c[i + 1] & 0xffff0000u) == 0x0A200000u && c[i + 2] == 0x05050000u && (c[i + 3] & 0xffff0000u) == 0x082A0000u) m_or_sky_fixx = i + 2;
		for (uint32_t i = m_or_sky_fixx; m_or_sky_fixx != ~0u && i < m_or_sky_fixx + 0x40 && m_or_sky_fixy == ~0u; i++)
			if (c[i] == 0x05020000u && c[i + 1] == 0x18650180u && c[i + 2] == 0x086000FFu) m_or_sky_fixy = i;
		for (uint32_t i = m_or_sky_fixy; m_or_sky_fixy != ~0u && i < m_or_sky_fixy + 0x60 && m_or_sky_roll == ~0u; i++)
			if (c[i] == 0x07060000u && c[i + 1] == 0x08410304u && c[i + 2] == 0x186100C8u) m_or_sky_roll = i + 2;
		if (m_or_sky_roll != ~0u) { m_or_sky_lo = m_or_sky_fixx - 0x10; m_or_sky_hi = m_or_sky_fixx + 0x300; }
		else m_or_sky_fixx = m_or_sky_fixy = ~0u;
	}
	m_cpu->hook_pc[21] = m_or_sky_roll;
	m_cpu->hook_pc[22] = m_or_sky_fixx;
	m_cpu->hook_pc[23] = m_or_sky_fixy;
	// ...and the pool the scenery's records come from: 1,200 of 22 words, linked to a list when a scene is set up (1.63:
	// 1800 LDI (list),AR0 / LDI (pool),AR1 / LDI $04AE,RC / ... / 180B STI R0,*AR1, which ends the list at the last
	// record). It is enough for the game's own window and for a third of what a draw distance of 600 % shows. As for the
	// Cruis'n games' object lists, more records are linked behind the last one: the upper half of the second RAM bank,
	// which no game uses (5,957 of them).
	uint32_t pool_pc = ~0u;
	if (win[0] != ~0u)
		for (uint32_t i = 12; i < 0x20000 && pool_pc == ~0u; i++)
			if (c[i] == 0x1540C100u && c[i - 1] == 0x15400105u && c[i - 2] == 0x1549C000u && c[i - 3] == 0x02690016u && c[i - 9] == 0x087B04AEu) pool_pc = i;
	m_cpu->hook_pc[31] = pool_pc;
	if (std::getenv("OFFROADHOOK_LOG"))
		std::fprintf(stderr, "Off Road hooks: 2D routine %06X-%06X wide %06X %06X left edge tests %u waits %u scenery window %06X %06X %06X %06X pool %06X anchors %06X %06X %06X sky %06X %06X %06X\n", m_or_2d_lo, m_or_2d_hi, reject[0], reject[1], left_n, wait_n, win[0], win[1], win[2], win[3], pool_pc, anchor_pick, anchor[0], anchor[1], m_or_sky_fixx, m_or_sky_fixy, m_or_sky_roll);
	// The native schedule (steady_cadence 3) needs nothing else: the main loop sets a word when a frame's work is done
	// (DC62: STI 1,(95A9)) and waits until the vertical interrupt has cleared it (DC42, DC7A). The interrupt counts the
	// vblanks since the last picture (95A7) and swaps the pages, clears the word and notes how many it were (95A8, the
	// frame's time step) once the drawing is done and the count has reached the rate the game asks for (EB39..EB47,
	// rate in 115A4). So the program runs from one wait to the next without time slices, the interrupt decides how many
	// vblanks a frame takes, and a frame never takes longer than the game asks for.
	m_sync_ready = wait_n > 0;
	m_cpu->refresh_hooks();
	const uint32_t reject0 = reject[0], reject1 = reject[1];
	const std::array<uint32_t, 4> window{win[0], win[1], win[2], win[3]};
	const uint32_t anchor0 = anchor[0], anchor1 = anchor[1];
	m_cpu->on_hook = [this, reject0, reject1, window, pool_pc, anchor0, anchor1, anchor_pick]() -> bool {
		const uint32_t pc = m_cpu->pc();
		if (pc == reject0 || pc == reject1) { m_cpu->set_reg_float(1, m_cpu->reg_float(1) + double(rom_patches.wide_margin)); return false; }
		if (const int tw = tween_hook(pc)) return tw == 2;
		for (int k = 0; k < kOffroadLoops; k++) if (pc == m_or_proj_pc[k]) { tween_offroad(m_or_proj_kind[k]); offroad_points(m_or_proj_kind[k]); return false; }
		if (pc == m_or_sky_fixx) { const double v = m_cpu->reg_float(0); m_or_sky_fx = float(v - std::floor(v)); return false; }
		if (pc == m_or_sky_fixy) { const double v = m_cpu->reg_float(0); m_or_sky_fy = float(v - std::floor(v)); m_or_sky_row = int32_t(std::floor(v)); return false; }
		if (pc == m_or_sky_roll)
		{
			if (int32_t(m_cpu->reg(1)) != m_or_sky_row) m_or_sky_fy = 0.0f;   // (kept at a limit)
			m_or_sky_cos = c3x_to_double(ram_peek(m_cpu->reg(11) + 5)); m_or_sky_sin = m_cpu->reg_float(6);
			return false;
		}
		if (pc == anchor0 || pc == anchor1 || pc == anchor_pick)
		{
			if (rom_patches.draw_distance_pct <= 100 && rom_patches.wide_margin <= 0) return false;   // (wide_live at 4:3)
			// (would the game have left it switched on: 19F1 ADDI radius,number / CMPI -16384 / BGT)
			auto counts = [this](uint32_t o) {
				const int32_t number = int32_t(ram_peek(o + 0xA));
				if (number >= 0) return true;
				return number + int32_t(std::floor(c3x_to_double(mem_peek(ram_peek(o + 0x14))))) > -16384;
			};
			if (pc == anchor_pick)
			{
				if (!counts(m_cpu->reg(10))) m_cpu->set_reg(2, 0x7fffffffu);   // (AR2 the object, R2 its number)
				return false;
			}
			// (AR1 the first anchor, AR0 the second; the flags are those of first - second: less or equal keeps the first)
			const bool first = counts(m_cpu->reg(9)), second = counts(m_cpu->reg(8));
			const uint32_t st = m_cpu->reg(21);
			if (first && !second) m_cpu->set_reg(21, st | 4u);            // (zero: the first)
			else if (second && !first) m_cpu->set_reg(21, st & ~14u);     // (neither zero, negative nor overflow: the second)
			return false;
		}
		if (pc == pool_pc)
		{
			// AR1 is the pool's last record; the instruction ends the list there. More records behind it, flags cleared
			// as the game's loop does, and the list ends at the last of them.
			constexpr uint32_t size = 0x16, base = 0x420000;
			const uint32_t count = uint32_t(m_ram1.size() - 0x20000) / size;
			uint32_t last = m_cpu->reg(9);
			if (last >= m_ram0.size()) return false;
			for (uint32_t k = 0; k < count; k++)
			{
				const uint32_t a = base + k * size;
				(k ? m_ram1[last - 0x400000] : m_ram0[last]) = a;
				m_ram1[a - 0x400000 + 5] = 0;
				last = a;
			}
			m_cpu->set_reg(9, last);
			return false;
		}
		for (int k = 0; k < 4; k++)
			if (pc == window[size_t(k)])
			{
				const int want = offroad_window(k);
				if (want > int32_t(m_cpu->reg(4))) m_cpu->set_reg(4, uint32_t(want));
				return false;
			}
		if ((m_ram0[pc] & 0xffff0000u) == 0x08200000u)   // a wait: LDI (x),R0 / BNE to itself (DP is 1 in all of them)
		{
			const bool waiting = m_ram0[0x10000u | (m_ram0[pc] & 0xffffu)] != 0;
			if (steady_cadence == 3 && m_sync_chunk > 0)
			{
				if (!waiting) { m_sync_alive = 120; return false; }   // (the main loop runs: emulated time stands still during its work)
				sync_hold();
				m_cpu->skip_rest_of_slice();
				return true;
			}
			if (waiting) m_cpu->skip_rest_of_slice();
			return false;
		}
		// (the others: a left edge test)
		const uint32_t st = m_cpu->reg(21);
		if (st & 8u)   // all four x negative
		{
			const int32_t m = -int32_t(rom_patches.wide_margin);
			if (int32_t(ram_peek(m_cpu->reg(11))) >= m || int32_t(ram_peek(m_cpu->reg(12))) >= m || int32_t(ram_peek(m_cpu->reg(13))) >= m || int32_t(ram_peek(m_cpu->reg(14))) >= m)
				m_cpu->set_reg(21, st & ~8u);
		}
		return false;
	};
}

// Off Road Challenge, subpixel: the places on the screen of the points a projection loop is about to work out (a hook
// at its RPTB, see setup_offroad_hooks). The game computes each as a float and stores it rounded down, over the
// point's place in the camera's space that it had put there a moment before - nothing of the float is left. So the
// same sum is done here, for all the points of this run (RC + 1 of them: three floats each at AR1, into three words
// each at AR3; the rotation at AR7 or AR4 - eleven words, the fourth and the eighth not part of it - the translation in R4
// to R6, the picture's middle in R7, the table of factors at AR0):
//     x = v * row0 + R4,  y = v * row1 + R5,  z = v * row2 + R6,  factor = table[whole part of z]
//     on the screen: factor * x + R7,  200 - factor * y
// and for the small far objects (kind 4) one factor for all of them: R7 * v.x + R4 and R5 - R7 * v.y.
// The game's own numbers have 24 bits; where the place computed here does not round down to the pixel the game
// sends, the corner keeps that pixel's middle (quad_points).
void MidVUnit::offroad_points(int kind)
{
	const uint32_t n = m_cpu->reg(27) + 1u, src = m_cpu->reg(9), dst = m_cpu->reg(11);
	if (n > 0x2AAu || m_cpu->reg(18) != 2u || m_or_fx.size() < 0x1000) return;
	if (kind & 8)
	{
		// Single points anew: AR3 is the list of their numbers (three words a point: also the place in the game's list
		// at (0x11201)), AR1 the model's points, R7 the height added to each; rotation and translation are the twelve
		// words at (0x1120C), the index is kept from below and from above, the picture's middle is (0x11230).
		const uint32_t list = m_ram0[0x11201], mat = m_ram0[0x1120C], table = m_cpu->reg(8);
		double m[12];
		for (uint32_t k = 0; k < 12; k++) m[k] = c3x_to_double(mem_peek(mat + k));
		const double lift = m_cpu->reg_float(7), mid = c3x_to_double(m_ram0[0x11230]);
		const int64_t last = int32_t(m_ram0[0x111A8]);
		if (interpolate && interp3d)
		{
			// (interp3d: the points as they are in the model, the height apart)
			ProjGroup g;
			g.src = src; g.table = table; g.kind = 8; g.last = last; g.mid = mid; g.lift = lift; g.n = n;
			for (int r = 0; r < 3; r++) { for (int c = 0; c < 3; c++) g.m[r * 3 + c] = m[r * 4 + c]; g.t[r] = m[r * 4 + 3]; }
			m_pg_points.resize(size_t(n) * 3); m_pg_slots.resize(n);
			for (uint32_t i = 0; i < n; i++)
			{
				const uint32_t number = mem_peek(dst + i);
				const int slot = offroad_slot(list + number);
				m_pg_slots[i] = number > 0x7FFu ? -1 : slot;
				for (uint32_t k = 0; k < 3; k++) m_pg_points[size_t(i) * 3 + k] = number > 0x7FFu ? 0.0f : float(c3x_to_double(mem_peek(src + number + k)));
			}
			proj_keep(g, m_pg_points.data(), m_pg_slots.data());
		}
		for (uint32_t i = 0; i < n; i++)
		{
			const uint32_t number = mem_peek(dst + i);
			const int slot = offroad_slot(list + number);
			if (number > 0x7FFu || slot < 0) continue;
			const double v0 = c3x_to_double(mem_peek(src + number)), v1 = c3x_to_double(mem_peek(src + number + 1)) + lift, v2 = c3x_to_double(mem_peek(src + number + 2));
			const double x = v0 * m[0] + m[3] + v1 * m[1] + v2 * m[2], y = v2 * m[6] + m[7] + v1 * m[5] + v0 * m[4], z = v1 * m[9] + m[11] + v0 * m[8] + v2 * m[10];
			m_or_fx[size_t(slot)] = m_or_fy[size_t(slot)] = -1e9f;
			if (!(std::fabs(z) < 1e9)) continue;
			const int64_t index = std::min(std::max<int64_t>(int64_t(std::floor(z)), -0x1000), last);
			const uint32_t at = uint32_t(int64_t(table) + index);
			const double factor = c3x_to_double(at >= kOffroadZTable && at - kOffroadZTable < m_or_ztable.size() ? m_or_ztable[at - kOffroadZTable] : mem_peek(at));
			m_or_fx[size_t(slot)] = float(factor * x + mid);
			m_or_fy[size_t(slot)] = float(200.0 - factor * y);
		}
		return;
	}
	const int slot = offroad_slot(dst);
	if (slot < 0 || offroad_slot(dst + 3u * n - 1u) != slot + int(3u * n) - 1) return;
	float *fx = m_or_fx.data() + slot, *fy = m_or_fy.data() + slot;
	if (kind & 4)
	{
		const double f = m_cpu->reg_float(7), x0 = m_cpu->reg_float(4), y0 = m_cpu->reg_float(5);
		for (uint32_t i = 0; i < n; i++)
		{
			fx[3 * i] = float(f * c3x_to_double(mem_peek(src + 3 * i)) + x0);
			fy[3 * i] = float(y0 - f * c3x_to_double(mem_peek(src + 3 * i + 1)));
		}
		if (interpolate && interp3d)
		{
			ProjGroup g;
			g.src = src; g.kind = 4; g.f = f; g.x0 = x0; g.y0 = y0; g.n = n;
			m_pg_points.resize(size_t(n) * 3); m_pg_slots.resize(n);
			for (uint32_t i = 0; i < n; i++)
			{
				m_pg_slots[i] = slot + int(3 * i);
				m_pg_points[size_t(i) * 3] = float(c3x_to_double(mem_peek(src + 3 * i))); m_pg_points[size_t(i) * 3 + 1] = float(c3x_to_double(mem_peek(src + 3 * i + 1))); m_pg_points[size_t(i) * 3 + 2] = 0.0f;
			}
			proj_keep(g, m_pg_points.data(), m_pg_slots.data());
		}
		return;
	}
	const uint32_t mat = m_cpu->reg(kind >> 4), table = m_cpu->reg(8);
	double m[11];
	for (uint32_t k = 0; k < 11; k++) m[k] = c3x_to_double(mem_peek(mat + k));
	const double tx = m_cpu->reg_float(4), ty = m_cpu->reg_float(5), tz = m_cpu->reg_float(6), mid = m_cpu->reg_float(7);
	const int64_t last = int32_t(m_ram0[0x111A8]);
	if (interpolate && interp3d)
	{
		ProjGroup g;
		g.src = src; g.table = table; g.kind = uint8_t(kind & 3); g.last = last; g.mid = mid; g.n = n;
		for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) g.m[r * 3 + c] = m[r * 4 + c];
		g.t[0] = tx; g.t[1] = ty; g.t[2] = tz;
		m_pg_points.resize(size_t(n) * 3); m_pg_slots.resize(n);
		for (uint32_t i = 0; i < n; i++)
		{
			m_pg_slots[i] = slot + int(3 * i);
			for (uint32_t k = 0; k < 3; k++) m_pg_points[size_t(i) * 3 + k] = float(c3x_to_double(mem_peek(src + 3 * i + k)));
		}
		proj_keep(g, m_pg_points.data(), m_pg_slots.data());
	}
	for (uint32_t i = 0; i < n; i++)
	{
		const double v0 = c3x_to_double(mem_peek(src + 3 * i)), v1 = c3x_to_double(mem_peek(src + 3 * i + 1)), v2 = c3x_to_double(mem_peek(src + 3 * i + 2));
		const double x = v0 * m[0] + tx + v1 * m[1] + v2 * m[2], y = v0 * m[4] + ty + v1 * m[5] + v2 * m[6], z = v0 * m[8] + tz + v1 * m[9] + v2 * m[10];
		fx[3 * i] = fy[3 * i] = -1e9f;
		if (!(std::fabs(z) < 1e9)) continue;
		int64_t index = int64_t(std::floor(z));
		if (kind & 1) index = std::max<int64_t>(index, -0x1000);
		if (kind & 2) index = std::min(index, last);
		const uint32_t at = uint32_t(int64_t(table) + index);
		// (the longer table of a longer draw distance is on a page of its own)
		const double factor = c3x_to_double(at >= kOffroadZTable && at - kOffroadZTable < m_or_ztable.size() ? m_or_ztable[at - kOffroadZTable] : mem_peek(at));
		fx[3 * i] = float(factor * x + mid);
		fy[3 * i] = float(200.0 - factor * y);
	}
}

// Off Road Challenge, a longer draw distance: for how many pieces of track ahead of the one the player is in (which 0
// and 1) or behind it (2 and 3) the game is to have the scenery - 0 and 2 where it loads more, 1 and 3 where it drops
// what is beyond. The game takes the larger of this and its own number.
//
// A track is a row of pieces (1.63: a table of four words each at (B4B4) - flags (bit 0 the first piece, the sign the
// last), number, the window, the piece's data; the player's is (B4B5)). The scenery of a piece - 30 to 70 objects - is
// made when the piece comes into the window and dropped when it leaves it (9B63 / 9B82 ahead, 9BA4 / 9BC2 behind; the
// objects' records come from one pool of 1,200). The window is a number of pieces that each piece has for itself, low
// half ahead and high half behind: two ahead in most of El Paso, which is 60,000 to 90,000 units - enough for the
// original's 47,296. Only what is in the window can be switched on by its distance (rom_patches.cpp), so with any draw
// distance the scenery of a whole piece appeared at once at 70,000 units, in the middle of the picture, when the player
// drove into the next piece (the user, 28 November 2026: "die kommen einfach reingeschossen"; and, when a fade by time
// had been laid over it: these are objects that should be there entirely and belong to the 600 %).
// So the window goes by distance: every piece whose border towards the player is nearer than the distance at which
// objects are switched on, and a little more for what stands beside the track - ahead and behind alike. (The game
// keeps one piece on the side the player is not driving to, (B4BD), and when a truck that had spun round faced
// forwards again the scenery of twenty pieces was made at once, in the middle of the picture.) The borders are in the
// pieces' data:
// lines on the ground that the game tells by which piece the player is in (9B2A; word 0 how many towards the next
// piece, four words each from word 1, then the same towards the piece before; word 0x10 the number of objects).
// The pool: its allocator (184D) does not look whether a record is left, and 1,200 records are seven to ten pieces of
// El Paso - 125,000 to 150,000 units, less than half of the 318,000 that 600 % draws. So the pool is made longer
// (setup_offroad_hooks), and a piece is only taken while 350 records stay free after it (a race's own objects -
// trucks, dust, splinters - use about 300); with fewer than 150 free the game's own number counts again and the far
// pieces go.
int MidVUnit::offroad_window(int which)
{
	constexpr int kKeepFree = 350, kLowWater = 150;
	const bool ahead = which < 2, drop = (which & 1) != 0;
	int free_records = 0;
	for (uint32_t a = m_ram0[0x1B754]; a && a < 0x440000 && free_records < 10000; a = ram_peek(a)) free_records++;
	if (drop && free_records < kLowWater) return 0;
	// where the game takes the player to be (9ADA: the camera's place, or the object it follows)
	double px = c3x_to_double(m_ram0[0x196FF]), pz = c3x_to_double(m_ram0[0x19701]);
	if (const uint32_t o = m_ram0[0x19803]; o && o < 0x20000 - 0xD) { px = c3x_to_double(m_ram0[o + 0xB]); pz = c3x_to_double(m_ram0[o + 0xD]); }
	// (the limits of the objects' distance are squares in units of 32; dropped a little farther out than loaded)
	const double limit = std::sqrt(double(m_ram0[drop ? 0x11207 : 0x11209])) * 32.0 * 1.15;
	auto last = [&](uint32_t e) { const uint32_t flags = mem_peek(e); return ahead ? int32_t(flags) < 0 : (flags & 1u) != 0; };
	int want = 0;
	uint32_t e = m_ram0[0x1B4B5];
	for (int j = 1; j <= 48 && !last(e); j++, e += ahead ? 4u : uint32_t(-4))
	{
		uint32_t p = mem_peek(e + 3);
		uint32_t n = mem_peek(p);
		p += 1;
		if (!ahead && n <= 4) { p += 4 * n; n = mem_peek(p); p += 1; }
		if (n > 4) break;   // (not a piece's data)
		double best = 1e30;
		for (uint32_t k = 0; k < n; k++, p += 4)
		{
			const double x0 = double(int32_t(mem_peek(p))), z0 = double(int32_t(mem_peek(p + 1))), dx = double(int32_t(mem_peek(p + 2))) - x0, dz = double(int32_t(mem_peek(p + 3))) - z0;
			const double len = dx * dx + dz * dz;
			const double u = len > 0 ? std::clamp(((px - x0) * dx + (pz - z0) * dz) / len, 0.0, 1.0) : 0.0;
			best = std::min(best, std::hypot(x0 + u * dx - px, z0 + u * dz - pz));
		}
		if (best < limit) want = j;
	}
	if (drop) return want;
	// what the pool has room for, from the last piece that is there on
	const int have = int(m_ram0[ahead ? 0x1B4B9 : 0x1B4BC]);
	int room = have;
	e = m_ram0[ahead ? 0x1B4B7 : 0x1B4BA];
	while (room < want && !last(e))
	{
		e += ahead ? 4u : uint32_t(-4);
		const int need = int(mem_peek(mem_peek(e + 3) + 0x10));
		if (need < 0 || need > 256 || free_records - need < kKeepFree) break;
		free_records -= need;
		room++;
	}
	return std::min(want, room);
}

// Off Road Challenge, subpixel: the sky between its whole pixels. The sky is squares of 256 pixels, sent by the 2D
// routine from a routine of its own (1.63: E228..). Where they lie comes from two numbers that the game makes whole
// before anything else: the heading times a factor (E232: FLOAT (heading),R0 / MPYF (factor),R0 / FIX R0,R5) and
// the pitch (E24D: FIX R0,R2, then kept between limits). Each corner is then the tile's place - whole numbers -
// turned by the camera's roll about the picture's middle and rounded down again:
//     x = whole(cx * cos - cy * sin) + 256,   y = whole(cy * cos + cx * sin) + 200
// (cos in the routine's frame, AR3 + 5; sin in R6: a third hook reads them where the kept row is taken up again, E27C:
// LDI *+AR3(4),R1 / SUBI $C8,R1 - and where the row was kept at a limit the pitch's fraction is not used; the frame's
// words are used for other things by the time the tiles are sent). Hooks at the two FIX keep what they cut off. For a
// tile the whole numbers cx, cy of each corner are found again from the corner that was sent (turned back and rounded; it must give
// that corner when computed forwards), the two fractions are added to them, and the corner is where that lies - so
// the roll's own rounding is gone too. A corner that is not found again stays as it was sent.
void MidVUnit::offroad_sky_shift(const VQuad &q)
{
	for (float &v : m_bd_corner) v = 0.0f;
	// (the 2D routine has its return address in R1: a call from the sky's routine)
	const uint32_t from = m_cpu->reg(1);
	if (!writer_is_2d() || from < m_or_sky_lo || from >= m_or_sky_hi || (q.dma[0] & 0x300) != 0x100) return;
	const double cs = m_or_sky_cos, sn = m_or_sky_sin, fx = m_or_sky_fx, fy = m_or_sky_fy;
	if (!(std::fabs(cs * cs + sn * sn - 1.0) < 0.02)) return;
	float delta[8];
	for (int v = 0; v < 4; v++)
	{
		const int x = int16_t(q.dma[2 + v * 2]), y = int16_t(q.dma[3 + v * 2]);
		const double ux = double(x) + 0.5 - 256.0, uy = double(y) + 0.5 - 200.0;
		const long gx = std::lround(ux * cs + uy * sn), gy = std::lround(uy * cs - ux * sn);
		bool found = false;
		for (int k = 0; k < 9 && !found; k++)
		{
			static const int kAround[9][2] = {{0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, 1}, {1, -1}, {-1, -1}};
			const double cx = double(gx + kAround[k][0]), cy = double(gy + kAround[k][1]);
			if (int(std::floor(cx * cs - cy * sn)) + 256 != x || int(std::floor(cy * cs + cx * sn)) + 200 != y) continue;
			found = true;
			delta[v * 2] = float((cx + fx) * cs - (cy + fy) * sn + 256.0 - (double(x) + 0.5));
			delta[v * 2 + 1] = float((cy + fy) * cs + (cx + fx) * sn + 200.0 - (double(y) + 0.5));
		}
		if (!found) return;
	}
	for (int i = 0; i < 8; i++) m_bd_corner[i] = delta[i];
}

// Widescreen: the sky of a scene is drawn by the 2D routine as 256 px squares, four columns of two from x0 (-259 .. -3)
// on - 1,024 px, a panorama that repeats (El Paso: after three columns). That covers the arcade's 512 px and stops in the
// margins. Each square is drawn again one period to the left and to the right where the four columns do not reach and a
// margin shows. The period is read from the columns themselves: the column that shows the first one's picture again.
void MidVUnit::offroad_sky(const VQuad &q)
{
	int x0 = 32767, x1 = -32768, y0 = 32767, y1 = -32768;
	for (int i = 0; i < 4; i++)
	{
		const int x = int16_t(q.dma[2 + i * 2]), y = int16_t(q.dma[3 + i * 2]);
		x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y);
	}
	if (!writer_is_2d() || (q.dma[0] & 0x300) != 0x100 || x1 - x0 != 256 || y1 - y0 != 256) { m_or_sky_n = 0; return; }
	if (m_or_sky_n == 0) { m_or_sky_first = x0; m_or_sky_y = y0; }
	if (y0 == m_or_sky_y)
	{
		const int col = (x0 - m_or_sky_first) / 256;
		const uint32_t tex = uint32_t(q.dma[14]) << 16 | q.dma[1];
		if (col >= 0 && col < 4)
		{
			m_or_sky_tex[col] = tex;
			if (col > 0 && tex == m_or_sky_tex[0] && m_or_sky_period != col * 256) m_or_sky_period = col * 256;
			else if (col == 3 && tex != m_or_sky_tex[0] && tex != m_or_sky_tex[1] && tex != m_or_sky_tex[2]) m_or_sky_period = 1024;
		}
	}
	m_or_sky_n++;
	if (!m_wide || !world_shown()) return;
	for (int side = -1; side <= 1; side += 2)
		for (int k = 1; k <= 2; k++)
		{
			const int x = x0 + side * k * m_or_sky_period;
			if (x + 256 > m_or_sky_first && x < m_or_sky_first + 1024) continue;   // (one of the four columns is there)
			if (x + 256 <= -m_wide || x >= 512 + m_wide) continue;
			VQuad c = q;
			for (int i = 0; i < 4; i++) c.dma[2 + i * 2] = uint16_t(int16_t(q.dma[2 + i * 2]) + side * k * m_or_sky_period);
			gpu_add_quad(c);
		}
}

// Cruis'n World, a longer draw distance, and the track that goes under water (Hawaii's tunnel; the user, 29 November
// 2026: "man sieht aus der Entfernung Sachen, die eigentlich unter Wasser gehoeren, und andersherum: im Tunnel Sachen,
// die ueber Wasser sein sollten").
//
// The game makes the scenery of the road's pieces ahead, a fixed number of pieces (2.4: 11, the word at D58C; the
// watcher at 7B4C adds it to the player's piece and promotes everything up to there), and it has no notion of what
// hides what: nothing of the sea's floor is to be seen from the coast road because it is not made yet, and nothing of
// the coast from the tunnel. With the look-ahead of a longer draw distance (71 pieces at 600 %) the corals and sharks
// stood on the sea a kilometre before the tunnel, and the cliffs behind its far end stood in the water around it.
// Where the track changes from one to the other the game says itself: a race has a list of events (2.4: sixteen words
// at the address in 7C57, the next one's number in D59F, each a piece and the number of a routine that runs when the
// player reaches the piece - 7ABC; an event comes into the list when its piece is loaded). Two of the routines switch
// the under-water backdrop on and off (A29F: OR $0200 into the flags; A2AB: ANDN - Hawaii: pieces 175 and 311), and
// two more the sounds of the sea in the stretches of tunnel that have windows (A330 / A33D set and clear EE05 -
// Hawaii: 180 to 235, 250 to 270, 291 to 306; between 270 and 291 the road is in the open for a moment, in a cove
// between cliffs, and those cliffs stood in the water outside the windows). So: the look-ahead reaches as far as the
// next of these four events that is still to come and no farther - but always the game's own 11 pieces, which is how
// far it sees across such a place by itself - and once the player is past it, it opens up again a piece a frame.
// Inside the tunnel one therefore sees to the end of the stretch one is in, or the game's 11 pieces.
// Everything is found in the program (another revision has other addresses); without a longer draw distance, or if
// something is not found, nothing is done.
void MidVUnit::world_zone_setup()
{
	m_wz = WorldZone{};
	const auto &c = m_ram0;
	const uint32_t n = 0x20000;
	// the watcher: LDI (car),AR1 / LDI *+AR1(50),AR1 / LDI *+AR1(1B),R4 / AND $FFFF,R4 / ADDI (look),R4 / CMPI (end),R4
	for (uint32_t i = 0; i + 5 < n && !m_wz.look; i++)
		if ((c[i] & 0xffff0000u) == 0x08290000u && c[i + 1] == 0x08490150u && c[i + 2] == 0x0844011Bu && c[i + 3] == 0x02E4FFFFu &&
		    (c[i + 4] & 0xffff0000u) == 0x02240000u && (c[i + 5] & 0xffff0000u) == 0x04A40000u)
		{ m_wz.car = c[i] & 0xffffu; m_wz.look = c[i + 4] & 0xffffu; }
	// the events: LDI (list),AR1 / ADDI (next),AR1 / LDI *AR1,R2 / LDI R2,AR0 / AND $FFFF,R2 / CMPI R2,R1 / BLT / LSH -16,AR0 / CALL dispatch
	uint32_t dispatch = 0;
	for (uint32_t i = 0; i + 8 < n && !m_wz.list; i++)
		if ((c[i] & 0xffff0000u) == 0x08290000u && (c[i + 1] & 0xffff0000u) == 0x02290000u && c[i + 2] == 0x0842C100u && c[i + 3] == 0x08080002u &&
		    c[i + 4] == 0x02E2FFFFu && c[i + 7] == 0x09E8FFF0u && (c[i + 8] >> 24) == 0x62u)
		{ m_wz.list = c[i] & 0xffffu; m_wz.next = c[i + 1] & 0xffffu; dispatch = c[i + 8] & 0xffffffu; }
	// the dispatcher: CMPI 0,AR0 / RETSEQ / PUSH AR0 / ADDI (table),AR0 - and the two routines among the table's
	if (dispatch && dispatch + 3 < n && (c[dispatch + 3] & 0xffff0000u) == 0x02280000u)
	{
		const uint32_t table = c[c[dispatch + 3] & 0xffffu];
		for (uint32_t k = 1; k < 64 && table + k < n; k++)
		{
			const uint32_t at = c[table + k];
			if (at < 0x100u || at + 12 >= n) continue;
			for (uint32_t j = at; j < at + 12; j++)
			{
				if (c[j] == 0x78800000u) break;   // (RETSU: the routine's end)
				if (c[j] == 0x10600200u && m_wz.enter < 0) { m_wz.enter = int(k); if ((c[j - 1] & 0xffff0000u) == 0x08200000u) m_wz.flags = c[j - 1] & 0xffffu; }
				if (c[j] == 0x03600200u && m_wz.leave < 0) m_wz.leave = int(k);
			}
		}
		// (the windows: PUSH R2 / PUSH AR2 / LDI 1,R0 / STI R0,(v) ... and SUBI R0,R0 / STI R0,(v) / RETSU, the same v)
		for (uint32_t k = 1; k + 1 < 64 && table + k + 1 < n && m_wz.glass_on < 0; k++)
		{
			const uint32_t on = c[table + k], off = c[table + k + 1];
			if (on < 0x100u || on + 4 >= n || off < 0x100u || off + 3 >= n) continue;
			if (c[on] == 0x0F220000u && c[on + 1] == 0x0F2A0000u && c[on + 2] == 0x08600001u && (c[on + 3] & 0xffff0000u) == 0x15200000u &&
			    c[off] == 0x18000000u && c[off + 1] == c[on + 3] && c[off + 2] == 0x78800000u)
			{ m_wz.glass_on = int(k); m_wz.glass_off = int(k + 1); }
		}
	}
	// (what the game is given as its look-ahead with this draw distance: rom_patches.cpp)
	const int full = 11 * std::clamp(rom_patches.draw_distance_pct, 25, kMaxDrawDistance) / 100;
	if (m_wz.car && m_wz.look && m_wz.list && m_wz.next && m_wz.enter >= 0 && m_wz.leave >= 0 && full > 11) { m_wz.full = full; m_wz.now = full; }
	if (std::getenv("ROMPATCH_LOG"))
		std::fprintf(stderr, "World zones: car %X look-ahead %X events %X next %X flags %X enter %d leave %d windows %d %d full %d\n", m_wz.car, m_wz.look, m_wz.list, m_wz.next, m_wz.flags, m_wz.enter, m_wz.leave, m_wz.glass_on, m_wz.glass_off, m_wz.full);
}

// (every frame, before the game runs)
void MidVUnit::world_zone_lookahead()
{
	const uint32_t holder = m_ram0[m_wz.car];
	if (!holder || holder + 0x50u >= m_ram0.size()) return;
	const uint32_t car = m_ram0[holder + 0x50u];
	const uint32_t list = m_ram0[m_wz.list], next = m_ram0[m_wz.next];
	if (!car || car + 0x1Bu >= m_ram0.size() || !list || list + 16u > m_ram0.size()) return;
	// (only while the game has its look-ahead at one of ours: not in the scenes that set it themselves)
	if (int32_t(m_ram0[m_wz.look]) != m_wz.now && int32_t(m_ram0[m_wz.look]) != m_wz.full) return;
	const int piece = int(m_ram0[car + 0x1Bu] & 0xffffu);
	// (Before the track goes under water the scenery of the sea's floor begins earlier than the event: Hawaii has a
	// coral rock at piece 160 or 161, fifteen pieces before it, which stood on the sea from 70 pieces away. The
	// look-ahead ends kEnterMargin pieces before that event - the rock comes when the game's own 11 pieces reach it.)
	constexpr int kEnterMargin = 24;
	// (the windows count under water only: whatever else a track may use these two events for is not a place to stop at)
	const bool under = m_wz.flags && (m_ram0[m_wz.flags] & 0x200u) != 0;
	int boundary = -1;
	for (uint32_t k = std::min(next, 16u); k < 16u && boundary < 0; k++)
	{
		const uint32_t e = m_ram0[list + k];
		if (e == 0xFFFFFFFFu) continue;
		const int kind = int(e >> 16);
		if (kind == m_wz.enter) boundary = std::max(0, int(e & 0xffffu) - kEnterMargin);
		else if (kind == m_wz.leave || (under && m_wz.glass_on >= 0 && (kind == m_wz.glass_on || kind == m_wz.glass_off))) boundary = int(e & 0xffffu);
	}
	const int want = boundary < 0 ? m_wz.full : std::clamp(boundary - piece, 11, m_wz.full);
	// (shorter at once - the end the game has reached stays, it never takes anything back; longer a piece a frame)
	m_wz.now = want < m_wz.now ? want : std::min(want, m_wz.now + 1);
	m_ram0[m_wz.look] = uint32_t(m_wz.now);
}

void MidVUnit::setup_world_feedback_hooks()
{
	for (uint32_t &h : m_cpu->hook_pc) h = ~0u;
	m_cpu->on_hook = nullptr;
	m_car_hits = 0;
	std::fill(std::begin(m_car_hit), std::end(m_car_hit), 0.0f);
	std::fill(std::begin(m_obj_hits), std::end(m_obj_hits), 0u);
	std::fill(std::begin(m_hit_obj), std::end(m_hit_obj), 0u);
	std::fill(std::begin(m_hit_frame), std::end(m_hit_frame), 0u);
	m_hit_next = 0;
	const auto &c = m_ram0;
	uint32_t carhit_pc = ~0u, player_addr = 0, object_pc = ~0u, wall_pc = ~0u, objinit_pc = ~0u, free_count_addr = 0;
	uint32_t loader_pc = ~0u, section_ptr_addr = 0, reject_pc = ~0u, clipl_pc[2] = {~0u, ~0u};
	uint32_t wait_vbl_pc = ~0u, wait_vbl_addr = 0, wait_swap_pc = ~0u, wait_swap_addr = 0;
	m_world_active_cell = 0;
	m_sort_wait = false;
	m_bd_lo = m_bd_hi = m_bd_base_addr = m_bd_step = m_bd_count = 0; m_bd_n = 0;
	const bool idle = idle_skip && !std::getenv("NOIDLESKIP");
	uint32_t sort_pc = ~0u, sort_head_addr = 0, sort_busy_addr = 0;
	m_wreck_addr = 0;
	for (uint32_t i = 0; i + 4 < 0x20000; ++i)
	{
		// The backdrop routine (world_backdrop): MPYF 244.4375,R2 / FIX R2,R2 / LDI R2,R6 / AND $FF,R6 turns the heading into
		// a place in the sky panorama; before it the pointer to the picture table is loaded (LDI (p),AR4 comes after), and in
		// its loops the picture's texture page is "LDI (base),R7 / ADDI *AR4++,R7".
		if (!m_bd_lo && c[i] == 0x0A627747u && c[i + 1] == 0x05020002u && c[i + 2] == 0x08060002u && c[i + 3] == 0x02E600FFu)
		{
			m_bd_lo = i - 0x12; m_bd_hi = i + 0x1D0;
			for (uint32_t k = i; k < i + 0x60; k++)
			{
				if ((c[k] & 0xffff0000u) == 0x082C0000u && c[k + 1] == 0x020C0002u)
				{
					const uint32_t table = c[c[k] & 0xffffu];
					if (table + 8 < 0x20000 && c[table] == 0)
					{
						m_bd_step = c[table + 1];
						for (uint32_t n = 1; n < 8 && !m_bd_count; n++) if (c[table + n] == 0) m_bd_count = n;
					}
				}
				if ((c[k] & 0xffff0000u) == 0x08270000u && c[k + 1] == 0x02472401u) m_bd_base_addr = c[k] & 0xffffu;
			}
		}
		// PLYRSPIN: compare AR1 with the player object, then call BEHINDCK.
		// The address of PLYCAR changes with the ROM revision; the instructions do not.
		if (carhit_pc == ~0u && (c[i] & 0xffff0000u) == 0x04A90000u &&
		    (c[i + 1] & 0xffff0000u) == 0x6A060000u &&
		    (c[i + 2] & 0xff000000u) == 0x62000000u &&
		    c[i + 3] == 0x04635480u && c[i + 4] == 0x6A090003u)
		{
			carhit_pc = i + 2;
			player_addr = c[i] & 0xffffu;
		}
		// World has a different roadside-object routine. This point follows its
		// overlap and height checks and dispatches by the collided object's type.
		if (object_pc == ~0u && c[i] == 0x0840010Fu && c[i + 1] == 0x02E000F0u &&
		    c[i + 2] == 0x04E00020u && c[i + 4] == 0x04E00030u)
			object_pc = i;
		// Guard rail / edge of the track: the routine that pushes a car back picks one of three scrape sounds; for the
		// player's car that is its own call (World 2.4: 1DD6 LDI table,AR2 / LDI 3,R0 / CMPI (player),AR4 / BEQ +3 /
		// CALL (other cars) / LDF 0.8,R0 / BU +6 / 1DDD CALL (player)). Hooked at the player's call: it runs on every
		// contact (three or four times while the car scrapes along; the effect has its own repeat guard).
		// (The pair "LDILT $162,AR2 / LDIGE $165,AR2" hooked before is the sound of changing the camera view.)
		if (wall_pc == ~0u && i + 6 < 0x20000 && c[i] == 0x08600003u && (c[i + 1] & 0xffff0000u) == 0x04AC0000u &&
		    c[i + 2] == 0x6A050003u && (c[i + 3] & 0xff000000u) == 0x62000000u && c[i + 4] == 0x0760F4CDu &&
		    c[i + 5] == 0x6A000006u && (c[i + 6] & 0xff000000u) == 0x62000000u)
			wall_pc = i + 6;
		// In World the wreck state is a global 0/1/2/3 rather than USA's flag.
		// This pair is the tumble-start path that writes state 2.
		if (!m_wreck_addr && c[i] == 0x08600002u && (c[i + 1] & 0xffff0000u) == 0x15200000u &&
		    c[i + 2] == 0x07605900u && c[i + 3] == 0x14400474u)
			m_wreck_addr = c[i + 1] & 0xffffu;
		// The section loader (World 2.4: 7C63 PUSH AR7 / STI R0,(count) / LDI 1,R0 / STI R0,(busy) / LDI (sections),R0 /
		// ADDI 1,R0 / STI / LDI 0,R0 / STI / LDI (next entry),AR7 / LDI *AR7,R0). A track's list of sections ends with
		// FFFFFFFF, which the game never reads: the race ends 15 pieces before it. With a longer look-ahead the loader
		// gets there, takes the words after the list for a section and allocates objects until none are left (Hawaii,
		// 400 %, piece 334). Hooked at its entry: at the end mark it returns without loading.
		if (loader_pc == ~0u && i + 10 < 0x20000 && c[i] == 0x0F2F0000u && (c[i + 1] & 0xffff0000u) == 0x15200000u &&
		    c[i + 2] == 0x08600001u && (c[i + 3] & 0xffff0000u) == 0x15200000u && (c[i + 4] & 0xffff0000u) == 0x08200000u &&
		    c[i + 5] == 0x02600001u && (c[i + 6] & 0xffff0000u) == 0x15200000u && c[i + 7] == 0x08600000u &&
		    (c[i + 8] & 0xffff0000u) == 0x15200000u && (c[i + 9] & 0xffff0000u) == 0x082F0000u && c[i + 10] == 0x0840C700u)
		{
			loader_pc = i;
			section_ptr_addr = c[i + 9] & 0xffffu;
		}
		// The main loop's two waits (World 2.4: 5576 LDI (vblanks),R0 / CMPI 1,R0 / BLT 5576: until a vblank has passed since
		// the last picture; 557A STI R0,(swap) / CALL sort / 557C LDI (swap),R0 / BNE 557C: until the vblank interrupt has
		// swapped the pages). Both spin on a word that only an interrupt changes: the rest of the time slice is skipped.
		// With the raised clock of a longer draw distance most of the instructions of a frame were these two loops.
		if (idle && wait_vbl_pc == ~0u && (c[i] & 0xffff0000u) == 0x08200000u && c[i + 1] == 0x04E00001u && c[i + 2] == 0x6A07FFFDu)
		{
			wait_vbl_pc = i;
			wait_vbl_addr = c[i] & 0xffffu;
		}
		if (idle && wait_swap_pc == ~0u && i >= 3 && (c[i] & 0xffff0000u) == 0x08200000u && c[i + 1] == 0x6A06FFFEu &&
		    (c[i - 1] & 0xff000000u) == 0x62000000u && c[i - 2] == (0x15200000u | (c[i] & 0xffffu)) && c[i - 3] == 0x08600001u)
		{
			wait_swap_pc = i;
			wait_swap_addr = c[i] & 0xffffu;
		}
		// The sort of the object list is also the main loop's wait for the page swap (World 2.4: 557A STI 1,(swap) / CALL
		// 63DE; 63E0 SUBI R6,R6 / LDI (list),AR0 / ... / LDI (swap),R0 / BEQD out / LDI *+AR1(12),R0 / LDI *+AR2(12),R1 /
		// CMPI R1,R0 / BGE no swap / ... / 63FF BR 63E0). It bubble-sorts the list of active objects by distance, far first,
		// and a pass that swapped nothing does not end it: the passes go on over the sorted list until the vblank interrupt
		// has swapped the pages. That is half of all instructions of a race picture (100 %: 49 %, 400 %: 55 % of 1.9
		// million). Hooked at the start of a pass: once the list is sorted, nothing can change before the interrupt, and
		// the rest of the time slice is skipped. With a longer draw distance the list is also sorted here (a stable sort,
		// the order the passes arrive at) instead of by dozens of passes over a thousand objects; at 100 % the game's own
		// passes do it.
		if (sort_pc == ~0u && i + 15 < 0x20000 &&
		    (c[i] & 0xffff0000u) == 0x08200000u && c[i + 1] == 0x78860000u && c[i + 2] == 0x18060006u &&
		    (c[i + 3] & 0xffff0000u) == 0x08280000u && c[i + 4] == 0x0849C000u && (c[i + 10] & 0xffff0000u) == 0x08200000u &&
		    (c[i + 11] & 0xffff0000u) == 0x6A250000u && c[i + 12] == 0x08400112u && c[i + 13] == 0x08410212u &&
		    c[i + 14] == 0x04800001u && (c[i + 15] & 0xffff0000u) == 0x6A0A0000u)
		{
			sort_pc = i + 2;
			sort_head_addr = c[i + 3] & 0xffffu;
			m_world_active_cell = c[sort_head_addr] < m_ram0.size() ? c[sort_head_addr] : 0;
			sort_busy_addr = c[i + 10] & 0xffffu;
		}
		// Widescreen: the display routine drops an object whose projected sphere lies beside the 512 px picture (World 2.4:
		// B2 FLOAT R4,R4 / LDF *AR3,R1 / MPYF R1,R4 (radius in pixels) / B5 MPYF3 R1,*AR6,R3 / ADDF3 R3,R4,R2 / ADDF
		// (half width),R2 / BLTD out ... SUBF R4,R3 / CMPF (half width),R3 / BGTD out). USA has a free delay slot there
		// for "ADDF margin,R4"; World has none, so the margin is added to R4 at B5 by a hook.
		if ((rom_patches.wide_margin > 0 || wide_live) && reject_pc == ~0u && c[i] == 0x05840004u && c[i + 1] == 0x0741C300u &&
		    c[i + 2] == 0x0A040001u && c[i + 3] == 0x24C301C6u && c[i + 4] == 0x20820304u)
			reject_pc = i + 3;
		// Widescreen: the polygon clipper (CLIP: every polygon wider or taller than 2,047 pixels - ground and hills near the
		// camera - is cut into pieces) drops a polygon, and every piece, whose four corners are all left of x = 0:
		//   AND3 *+AR0(IR0),*AR0,R0 / AND *+AR0(4),R0 / AND *+AR0(6),R0 / BLTD out     (twice: the polygon, then each piece)
		// The right edge is a constant that rom_patches moves by the margin; the left edge is the sign bit. In the left
		// margin the ground and the hills therefore ended with a straight edge wherever such a polygon was cut (China at the
		// wall, Germany, Italy, Japan). At the branch a hook takes the negative flag back unless all four corners are left of
		// the margin as well.
		if ((rom_patches.wide_margin > 0 || wide_live) && c[i] == 0x21E040C0u && c[i + 1] == 0x02C00004u && c[i + 2] == 0x02C00006u && (c[i + 3] & 0xffff0000u) == 0x6A270000u)
		{
			if (clipl_pc[0] == ~0u) clipl_pc[0] = i + 3;
			else if (clipl_pc[1] == ~0u) clipl_pc[1] = i + 3;
		}
		// World OBJ_INIT links 1,100 records of 0x1c words. At this point AR0
		// is the final record; the following STI R0,*AR0 terminates the list.
		if (rom_patches.draw_distance_pct > 100 && objinit_pc == ~0u && i + 0x65 < c.size() &&
		    c[i] == 0x087B044Bu && (c[i + 1] & 0xff000000u) == 0x64000000u &&
		    c[i + 2] == 0x1549C000u && c[i + 3] == 0x08080009u &&
		    c[i + 4] == 0x0269001Cu && c[i + 5] == 0x08600000u &&
		    c[i + 6] == 0x1540C000u &&
		    (c[i + 0x63] & 0xffff0000u) == 0x08200000u &&
		    c[i + 0x64] == 0x18600001u &&
		    c[i + 0x65] == (0x15200000u | (c[i + 0x63] & 0xffffu)))
		{
			objinit_pc = i + 5;
			free_count_addr = c[i + 0x63] & 0xffffu;
		}
	}
	if (std::getenv("WORLDHOOK_LOG"))
		std::fprintf(stderr, "World FFB hooks: car=%06X object=%06X wall=%06X player pointer=%04X wreck=%04X pool=%06X free-count=%04X loader=%06X next-section=%04X wide=%06X waits=%06X/%06X\n", carhit_pc, object_pc, wall_pc, player_addr, m_wreck_addr, objinit_pc, free_count_addr, loader_pc, section_ptr_addr, reject_pc, wait_vbl_pc, wait_swap_pc);
	if (carhit_pc == ~0u) return;
	m_cpu->hook_pc[0] = carhit_pc;
	m_cpu->hook_pc[1] = object_pc;
	m_cpu->hook_pc[2] = wall_pc;
	m_cpu->hook_pc[3] = objinit_pc;
	m_cpu->hook_pc[4] = loader_pc;
	m_cpu->hook_pc[5] = reject_pc;
	m_cpu->hook_pc[9] = clipl_pc[0];
	m_cpu->hook_pc[10] = clipl_pc[1];
	m_cpu->hook_pc[6] = wait_vbl_pc;
	m_cpu->hook_pc[7] = wait_swap_pc;
	m_cpu->hook_pc[8] = idle ? sort_pc : ~0u;
	// The native schedule (steady_cadence 3) for World: its main loop is USA's, with the governor's rate a constant
	// (World 2.4: 5576 LDI (vblanks),R0 / CMPI 1,R0 / BLT 5576), the swap waited for at 557C and at the other places that
	// poll the same word right after setting it (4A1F, 5590: the cold start of a screen).
	uint32_t swap_more[2] = {~0u, ~0u};
	if (wait_swap_pc != ~0u)
		for (uint32_t i = 0, k = 0; i + 1 < 0x20000 && k < 2; i++)
			if (i != wait_swap_pc && c[i] == (0x08200000u | wait_swap_addr) && c[i + 1] == 0x6A06FFFEu) swap_more[k++] = i;
	m_cpu->hook_pc[19] = swap_more[0];
	m_cpu->hook_pc[20] = swap_more[1];
	// ...and USA's COMM_HOLDFORA2D, until the A-D converter's interrupts have read the wheel and the pedals (World 2.4:
	// 7776 LDI (state),R1 / CMPI 3,R1 / BNE 7776)
	uint32_t a2d_pc = ~0u, a2d_addr = 0;
	for (uint32_t i = 0; i + 2 < 0x20000 && a2d_pc == ~0u; i++)
		if ((c[i] & 0xffff0000u) == 0x08210000u && c[i + 1] == 0x04E10003u && c[i + 2] == 0x6A06FFFDu) { a2d_pc = i; a2d_addr = c[i] & 0xffffu; }
	m_cpu->hook_pc[21] = a2d_pc;
	// subpixel, the backdrop (world_backdrop_shift): the FIX that makes the heading a whole number of pixels, and in the
	// backdrop's routine the roll's sine and cosine (LDF 0.0,R0 / STF R0,(sin) / LDF 1.0,R0 / STF R0,(cos)) and the end
	// of the list of corners (PUSH AR1 / LDI (end),AR1 / LDI 3,AR6)
	m_bd_fix_pc = ~0u; m_bd_sin_addr = m_bd_cos_addr = m_bd_ptr_addr = 0; m_bd_frac = 0.0f;
	if (subpixel && m_bd_lo)
	{
		for (uint32_t i = m_bd_lo; i + 3 < m_bd_hi + 0x80 && i + 3 < 0x20000; i++)
		{
			if (m_bd_fix_pc == ~0u && c[i] == 0x0A627747u && c[i + 1] == 0x05020002u) m_bd_fix_pc = i + 1;
			if (!m_bd_sin_addr && c[i] == 0x07608000u && (c[i + 1] & 0xffff0000u) == 0x14200000u && c[i + 2] == 0x07600000u && (c[i + 3] & 0xffff0000u) == 0x14200000u)
			{ m_bd_sin_addr = c[i + 1] & 0xffffu; m_bd_cos_addr = c[i + 3] & 0xffffu; }
			if (!m_bd_ptr_addr && c[i] == 0x0F290000u && (c[i + 1] & 0xffff0000u) == 0x08290000u && c[i + 2] == 0x086E0003u) m_bd_ptr_addr = c[i + 1] & 0xffffu;
		}
	}
	m_cpu->hook_pc[22] = m_bd_fix_pc;
	m_sync_in_addr = wait_vbl_addr; m_sync_rate_addr = 0; m_sync_rate_imm = 1;
	m_sync_ready = wait_vbl_pc != ~0u && wait_swap_pc != ~0u;
	proj_find_loops();
	m_cpu->refresh_hooks();
	const uint32_t clipl0 = clipl_pc[0], clipl1 = clipl_pc[1];
	m_cpu->on_hook = [this, carhit_pc, object_pc, wall_pc, objinit_pc, free_count_addr, player_addr, loader_pc, section_ptr_addr, reject_pc, clipl0, clipl1,
	                  wait_vbl_pc, wait_vbl_addr, wait_swap_pc, wait_swap_addr, sort_pc, sort_head_addr, sort_busy_addr, swap_more, a2d_pc, a2d_addr]() -> bool {
		const uint32_t pc = m_cpu->pc();
		if (const int tw = tween_hook(pc)) return tw == 2;
		if (proj_loop_hook(pc)) return false;
		const bool native = steady_cadence == 3 && m_sync_chunk > 0;
		if (native && pc == wait_vbl_pc) return sync_governor();
		if (native && pc == a2d_pc)
		{
			if (m_ram0[a2d_addr] == 3) return false;
			sync_hold();
			m_cpu->skip_rest_of_slice();
			return true;
		}
		if (native && (pc == wait_swap_pc || pc == swap_more[0] || pc == swap_more[1]))
		{
			if (m_ram0[wait_swap_addr] == 0) return false;
			sync_hold();
			m_cpu->skip_rest_of_slice();
			return true;
		}
		if (pc == m_bd_fix_pc) { const double v = m_cpu->reg_float(2); m_bd_frac = float(v - std::floor(v)); return false; }
		if (pc == sort_pc)
		{
			if (m_ram0[sort_busy_addr] == 0) { m_sort_wait = false; return false; }   // the swap has happened: the pass leaves
			if (m_sort_wait) { if (steady_cadence == 3 && m_sync_chunk > 0) sync_hold(); m_cpu->skip_rest_of_slice(); return true; }   // sorted, still waiting
			auto word = [&](uint32_t a) -> uint32_t * {
				if (a < m_ram0.size()) return &m_ram0[a];
				if (a >= 0x400000 && a - 0x400000 < m_ram1.size()) return &m_ram1[a - 0x400000];
				return nullptr;
			};
			const uint32_t head = m_ram0[sort_head_addr];   // the cell that points to the first object
			uint32_t *hp = word(head);
			if (!hp) return false;
			m_sort_nodes.clear();
			for (uint32_t o = *hp; o && m_sort_nodes.size() < 8192; )
			{
				const uint32_t *link = word(o), *key = word(o + 0x12);
				if (!link || !key) return false;             // not a list as expected: the game's passes run as they are
				m_sort_nodes.push_back({int32_t(*key), o});
				o = *link;
			}
			if (m_sort_nodes.size() >= 8192) return false;
			// the game swaps two neighbours when the first one's distance is smaller: far first, equal ones keep their order
			const auto far_first = [](const SortNode &a, const SortNode &b) { return a.key > b.key; };
			if (!std::is_sorted(m_sort_nodes.begin(), m_sort_nodes.end(), far_first))
			{
				if (rom_patches.draw_distance_pct <= 100) return false;   // the original distance: the game's own passes
				std::stable_sort(m_sort_nodes.begin(), m_sort_nodes.end(), far_first);
				*hp = m_sort_nodes.front().obj;
				for (size_t k = 0; k < m_sort_nodes.size(); k++)
					*word(m_sort_nodes[k].obj) = k + 1 < m_sort_nodes.size() ? m_sort_nodes[k + 1].obj : 0u;
			}
			m_sort_wait = true;
			if (steady_cadence == 3 && m_sync_chunk > 0) sync_hold();
			m_cpu->skip_rest_of_slice();
			return true;
		}
		if (pc == wait_vbl_pc || pc == wait_swap_pc)
		{
			const bool waiting = pc == wait_vbl_pc ? int32_t(m_ram0[wait_vbl_addr]) < 1 : m_ram0[wait_swap_addr] != 0;
			if (waiting) { m_cpu->skip_rest_of_slice(); return true; }
			return false;
		}
		if (pc == clipl0 || pc == clipl1)
		{
			const uint32_t st = m_cpu->reg(21);
			if (st & 8u)   // all four x negative
			{
				const uint32_t a = m_cpu->reg(8);
				const int32_t m = -int32_t(rom_patches.wide_margin);
				if (int32_t(ram_peek(a)) >= m || int32_t(ram_peek(a + 2)) >= m || int32_t(ram_peek(a + 4)) >= m || int32_t(ram_peek(a + 6)) >= m)
					m_cpu->set_reg(21, st & ~8u);
			}
			return false;
		}
		if (pc == reject_pc)
		{
			// (testing. WMREJ=<px>: another margin for this test alone. With car_log_frames (CARZLOG and --shot): every object
			// that reaches the test - id, flags, where its sphere lies on the screen, and whether the test keeps it)
			static const char *const wr = std::getenv("WMREJ");
			if (!wr && rom_patches.wide_margin <= 0) return false;   // (wide_live at 4:3)
			// (608 pixels more than the picture's margin: the spheres of some large ground pieces are smaller than the pieces,
			// which on the cabinet shows as a corner of ground missing at the picture's edge now and then, and in the wide
			// picture as a wedge of horizon colour in the lower corners - Japan, Italy. 3 % more polygons in Japan.)
			const double margin = wr ? std::atof(wr) : double(rom_patches.wide_margin) + 608.0;
			if (car_log_frames > 0)
			{
				const uint32_t o = m_cpu->reg(8), ar6 = m_cpu->reg(14);
				const double r = m_cpu->reg_float(4), inv = m_cpu->reg_float(1);
				const double x = c3x_to_double(ram_peek(ar6)), y = c3x_to_double(ram_peek(ar6 - 1)), z = c3x_to_double(ram_peek(ar6 + 1));
				const double hw = c3x_to_double(ram_peek(ar6 + 3)), hh = c3x_to_double(ram_peek(ar6 + 2));
				const double sx = x * inv, sy = y * inv, rr = r + margin;
				const bool keep = sx + rr + hw >= 0 && sx - rr <= hw && sy + rr + hh >= 0 && sy - rr + hh <= 512;
				std::fprintf(stderr, "OBJ f%llu %06X id %04X flags %08X z %.0f screen x %.0f y %.0f radius %.0f : %s%c", (unsigned long long)m_frame_count, o, ram_peek(o + 0xF) & 0xffffu, m_cpu->reg(6),
				             z, sx + hw, sy + hh, r, keep ? "kept" : "dropped", 10);
			}
			m_cpu->set_reg_float(4, m_cpu->reg_float(4) + margin);
			return false;
		}
		if (pc == loader_pc)
		{
			const uint32_t entry = m_ram0[section_ptr_addr];
			const uint32_t flags = entry >= 0xC00000u && entry - 0xC00000u < m_rom.size() ? m_rom[entry - 0xC00000u] : ram_peek(entry);
			if (flags == 0xffffffffu)
			{
				// the end of the track's section list: return to the caller (the return address is on the stack)
				const uint32_t sp = m_cpu->reg(20);
				m_cpu->set_pc(ram_peek(sp));
				m_cpu->set_reg(20, sp - 1);
			}
			return false;
		}
		if (pc == objinit_pc)
		{
			constexpr uint32_t size = 0x1c, base = 0x420000;
			const uint32_t count = uint32_t(m_ram1.size() - 0x20000) / size;
			uint32_t last = m_cpu->reg(8), linked = 0;
			for (; linked < count; ++linked)
			{
				const uint32_t next = base + linked * size;
				if (last >= 0x400000 && last - 0x400000 < m_ram1.size())
					m_ram1[last - 0x400000] = next;
				else if (last < m_ram0.size()) m_ram0[last] = next;
				else break;
				last = next;
			}
			m_cpu->set_reg(8, last);
			m_ram0[free_count_addr] += linked; // World OFREECNT
			return false;
		}
		auto rd = [&](uint32_t a) -> uint32_t {
			if (a < m_ram0.size()) return m_ram0[a];
			if (a >= 0x400000 && a - 0x400000 < m_ram1.size()) return m_ram1[a - 0x400000];
			return 0;
		};
		if (pc == carhit_pc)
		{
			const uint32_t other = m_cpu->reg(8), me = m_cpu->reg(9);
			if (!me || me != m_ram0[player_addr]) return false;
			const double dx = c3x_to_double(rd(other + 1)) - c3x_to_double(rd(me + 1));
			const double dz = c3x_to_double(rd(other + 3)) - c3x_to_double(rd(me + 3));
			const double yrot = c3x_to_double(rd(me + 0x45)) + 1.5707963;
			const double fx = std::cos(yrot), fz = std::sin(yrot), len = std::max(1.0, std::hypot(dx, dz));
			m_car_hit[0] = float(m_cpu->reg_float(3));
			m_car_hit[1] = float(m_cpu->reg_float(0));
			m_car_hit[2] = float((dx * fx + dz * fz) / len);
			// (with its sign: the game's angles grow to the left, its left is the front turned by +90 degrees, (-fz, fx); so
			// the cross product is positive with the other car on the right. Telemetry takes side and amount apart.)
			m_car_hit[3] = float((dx * fz - dz * fx) / len);
			++m_car_hits;
			if (std::getenv("WORLDHOOK_LOG")) std::fprintf(stderr, "World CARHIT frame %llu speed %.1f turn %+.3f long %+.2f lat %+.2f (+ right)\n",
				(unsigned long long)m_frame_count, m_car_hit[0], m_car_hit[1], m_car_hit[2], m_car_hit[3]);
		}
		else if (pc == wall_pc)
		{
			++m_obj_hits[2];
			if (std::getenv("WORLDHOOK_LOG")) std::fprintf(stderr, "World WALLHIT frame %llu sound %u\n", (unsigned long long)m_frame_count, m_cpu->reg(10));
		}
		else if (pc == object_pc)
		{
			const uint32_t car = m_cpu->reg(8), obj = m_cpu->reg(9);
			if (!player_addr || car != m_ram0[player_addr] || !car) return false;
			for (int k = 0; k < 8; ++k)
				if (m_hit_obj[k] == obj && m_frame_count - m_hit_frame[k] < 40) { m_hit_frame[k] = m_frame_count; return false; }
			m_hit_obj[m_hit_next] = obj; m_hit_frame[m_hit_next] = m_frame_count; m_hit_next = (m_hit_next + 1) & 7;
			const uint32_t id = rd(obj + 0xf), type = id & 0xf0, sub = id & 0xf;
			if (type == 0x60) return false;
			if (type == 0x50) m_obj_hits[sub == 3 ? 0 : 3]++; // roadkill
			else if (type == 0x30 || type == 0x70) m_obj_hits[1]++;
			else if (type == 0x20) m_obj_hits[sub == 1 ? 0 : 1]++;
			else m_obj_hits[4]++;
			if (std::getenv("WORLDHOOK_LOG")) std::fprintf(stderr, "World OBJECTHIT frame %llu id %04X\n", (unsigned long long)m_frame_count, id);
		}
		return false;
	};
}

void MidVUnit::setup_idle_hooks()
{
	for (uint32_t &h : m_cpu->hook_pc) h = ~0u;
	m_cpu->on_hook = nullptr;
	const bool idle = idle_skip && !std::getenv("NOIDLESKIP");
	const std::vector<uint32_t> &c = m_ram0;
	uint32_t sync_pc = ~0u, sort_entry = ~0u, sort_top = ~0u, dact_pc = ~0u, dact_skip = ~0u, snd_pc = ~0u, objinit_pc = ~0u, ofreecnt = 0, debris_ptr = 0, routine_pc = ~0u, routine_tab = 0, wdog_pc = ~0u, palq_pc = ~0u, palq_free = 0, palq_active = 0, hit_pc = ~0u, text_pc = ~0u, textend_pc = ~0u, carhit_pc = ~0u, mapfull_pc = ~0u;
	m_ofree_addr = 0;
	m_wreck_addr = 0;
	m_activehi_addr = 0;
	if (rom_patches.draw_distance_pct > 100)
	{
		// ACTIVEHI1 / ACTIVEHI as the draw distance patch left them (75000 and 80000 times the same factor)
		const double k = double(rom_patches.draw_distance_pct) / 100.0;
		const uint32_t a1 = uint32_t(75000 * k), a2 = uint32_t(80000 * k);
		for (uint32_t i = 0; i + 1 < 0x20000; i++)
			if (c[i] == a1 && c[i + 1] == a2) { m_activehi_addr = i; break; }
	}
	for (uint32_t i = 0; i + 8 < 0x20000; i++)
	{
		// (a)
		if (idle && (c[i] & 0xffff0000u) == 0x08200000u && (c[i + 1] & 0xffff0000u) == 0x04A00000u && (c[i] & 0xffff) == (c[i + 1] & 0xffff) &&
		    c[i + 2] == 0x6A05FFFEu && c[i + 3] == 0x78800000u && sync_pc == ~0u)
		{
			sync_pc = i + 1;
			m_idle_sync_addr = c[i] & 0xffff;
		}
		// (b)  LDI 1,R0 / STI R0,(CLEARRDY) / SUBI R6,R6 / LDI (OACTIVEI),AR0 / LDI *AR0,AR1
		if (idle && c[i] == 0x08600001u && (c[i + 1] & 0xffff0000u) == 0x15200000u && c[i + 2] == 0x18060006u &&
		    (c[i + 3] & 0xffff0000u) == 0x08280000u && c[i + 4] == 0x0849C000u && sort_entry == ~0u)
		{
			sort_entry = i;
			sort_top = i + 2;
			m_idle_flag_addr = c[i + 1] & 0xffff;
		}
		// MWAIT0 in the main loop: LDI (INFRAMES),R0 / CMPI (FRAMRATE),R0 / BLT MWAIT0  -> the frame governor's address
		if ((c[i] & 0xffff0000u) == 0x08200000u && (c[i + 1] & 0xffff0000u) == 0x04A00000u && c[i + 2] == 0x6A07FFFDu && m_framrate_addr == 0)
		{
			m_framrate_addr = c[i + 1] & 0xffff;
			m_mwait0_pc = i;
		}
		// (c) BGD_WATCHER "activate the next scenery section":  CMPF (DACT_DIST),R0 / BGT NOACT / LDI AR0,AR2 / CALL activate /
		//     LDI (DGROUP_COUNT),AR1 / MPYI 5,AR1. With a longer view distance more sections are wanted than the 20-entry section table
		//     holds, so the activation is held back while the table is nearly full.
		if (rom_patches.draw_distance_pct > 100 && (c[i] & 0xffff0000u) == 0x04200000u && (c[i + 1] & 0xffff0000u) == 0x6A090000u &&
		    c[i + 2] == 0x080A0008u && (c[i + 3] & 0xff000000u) == 0x62000000u && (c[i + 4] & 0xffff0000u) == 0x08290000u &&
		    c[i + 5] == 0x0AE90005u && dact_pc == ~0u)
		{
			dact_pc = i + 1;   // the branch: taken = no activation
			// ... LDI (CAMERAPOSI),R2 / CALL GET_XZ_DISTANCE / CMPF ...   and   ... MPYI 5,AR1 / ADDI (DGROUPSI),AR1
			if (i >= 2 && (c[i - 2] & 0xffff0000u) == 0x08220000u) m_campos_ptr_addr = c[i - 2] & 0xffff;
			if ((c[i + 6] & 0xffff0000u) == 0x02290000u) m_dgroups_ptr_addr = c[i + 6] & 0xffff;
			dact_skip = i + 2 + (c[i + 1] & 0xffff);
			m_dgroup_count_addr = c[i + 4] & 0xffff;
		}
		// (d) SNDFX, the start of a sound effect: ONESNDFX: LDI 255,R0 / SNDFX: PUSH R1 / PUSH R2 / PUSH R3 / PUSH AR0 / PUSH R0 /
		//     LDI (_MODE),R1. The sound index in AR2 tells which object the player's car just hit (force feedback).
		if (c[i] == 0x086000FFu && c[i + 1] == 0x0F210000u && c[i + 2] == 0x0F220000u && c[i + 3] == 0x0F230000u &&
		    c[i + 4] == 0x0F280000u && c[i + 5] == 0x0F200000u && (c[i + 6] & 0xffff0000u) == 0x08210000u && snd_pc == ~0u)
			snd_pc = i + 1;
		// (e) end of OBJ_INIT: LDI 1099,RC / RPTB / STI AR1,*AR0 / LDI AR1,AR0 / ADDI OBJSIZ,AR1 / LDI 0,R0 / STI R0,*AR0.
		//     * Bug fix of the original: OBJ_INIT empties every object list except ROAD_DEBRIS, and several screen changes call it
		//       without INIT_RDDEBRIS. Debris objects (barrels, barriers) that were active then stay in that list although they are
		//       free; once they are handed out again the collision scan over the list never ends (watchdog reset). The list is
		//       emptied here as well.
		//     * With a longer draw distance the 1100 objects run out (scenery sections are held back, or the game locks up), so more
		//       objects in the unused RAM at 0x420000 are linked onto the end of the free list.
		if (c[i] == 0x087B044Bu && (c[i + 1] & 0xffff0000u) == 0x64000000u && c[i + 2] == 0x1549C000u &&
		    c[i + 3] == 0x08080009u && c[i + 4] == 0x02690022u && c[i + 5] == 0x08600000u && c[i + 6] == 0x1540C000u && objinit_pc == ~0u)
		{
			objinit_pc = i + 5;
			for (uint32_t j = i; j > 8 && j + 30 > i; j--)   // OFREECNT: LDI 1100,R0 / STI R0,(OFREECNT) at the start of OBJ_INIT
				if (c[j] == 0x0860044Cu && (c[j + 1] & 0xffff0000u) == 0x15200000u) { ofreecnt = c[j + 1] & 0xffff; break; }
		}
		// (f) SECTION_ROUTINE (OVERLAY.ASM), called when the car passes a point of the track that has a routine:
		//     CMPI 0,AR0 / RETSEQ / ADDI (ROUTINE_TABLEI),AR0 / LDI *AR0,AR0 / CALLU AR0. The hook sits on the CALLU.
		//     The towers of both San Francisco bridges share one palette: red for the first bridge; routine 12 (TOWER_PAL_LD) repaints
		//     it grey at a point between the bridges, routine 13 (TOWER_PAL_RESTORE) makes it red again. With the original view
		//     distance the second bridge only comes into sight after that point; with a longer one it is seen red first and turns
		//     grey on the way. So the repaint is done as soon as the car leaves the first bridge (routine 17 / 11, BRIDGE_OFF), which
		//     is behind the camera from then on.
		if (c[i] == 0x04E80000u && c[i + 1] == 0x78850000u && (c[i + 2] & 0xffff0000u) == 0x02280000u && c[i + 3] == 0x0848C000u &&
		    c[i + 4] == 0x70000008u && routine_pc == ~0u)
		{
			routine_pc = i + 4;
			routine_tab = c[c[i + 2] & 0xffff];
		}
		// PALXFER_GET (PALL.ASM): PUSH R0 / LDI 1,R0 / STI R0,(AVAILABLE) / LDI (PALXFER_FREE),AR0 / LDI *AR0,R0 / STI R0,(PALXFER_FREE) /
		// LDI (PALXFER_ACTIVE),R0 / STI R0,*AR0 / STI AR0,(PALXFER_ACTIVE).
		// Bug fix of the original: palette changes are queued (128 blocks) and the vblank interrupt carries out 12 per frame. With
		// the queue full, PALXFER_FREE is 0 and the release build takes block 0 without a check (the debug build stops there):
		// PAL_SET then writes its transfer over RAM words 0..3, the reset and interrupt vectors, and the next vblank interrupt
		// jumps into data. Loading a leg's palettes queues many at once; whether the queue overflows depends on how fast the CPU
		// queues compared to the vblank rate. When the queue is full the pending transfers are carried out at once (what the
		// interrupt would do over the next frames) and their blocks freed.
		if (c[i] == 0x0F200000u && c[i + 1] == 0x08600001u && (c[i + 2] & 0xffff0000u) == 0x15200000u && (c[i + 3] & 0xffff0000u) == 0x08280000u &&
		    c[i + 4] == 0x08400000u && c[i + 5] == (0x15200000u | (c[i + 3] & 0xffff)) && (c[i + 6] & 0xffff0000u) == 0x08200000u &&
		    c[i + 7] == 0x15400000u && c[i + 8] == (0x15280000u | (c[i + 6] & 0xffff)) && palq_pc == ~0u)
		{
			palq_pc = i + 3;
			palq_free = c[i + 3] & 0xffff;
			palq_active = c[i + 6] & 0xffff;
		}
		// COLSGCK (COLLA.ASM), "GOT A COLLISION": a car (AR0) touches an object of the sign or debris list (AR1):
		//   NOP / LDI *+AR0(OCARBLK),AR5 / LDI *+AR1(OID),R0 / AND TYPE_M,R0 / CMPI TSC_IGNORE,R0.
		// Every roadside object that can be driven into ends up here (signs, posts, lamps, bushes, barrels, barriers, cones,
		// trees, and the animals of ROADKILL.ASM), for the player and for the other cars. Hits of the player's car are counted
		// for the force feedback.
		if (c[i] == 0x0C800000u && c[i + 1] == 0x084D001Bu && c[i + 2] == 0x0840010Fu && c[i + 3] == 0x02E000F0u && c[i + 4] == 0x04E00060u && hit_pc == ~0u)
			hit_pc = i + 1;
		// TEXT_OUTPUT (TEXT.ASM), TEXT_RET: a string of the text list is about to be drawn, letter by letter:
		//   SUBI R0,R2 / CLRI RS / CMPI -32,RS / BNE +2 / CLRI RS / NOP *AR2++ / LDI *AR2,AR0 / LSH RS,AR0
		// (R2 = left edge, R3 = top, AR4 = the text structure); the routine starts 23 words before with PUSH AR4 .. BUD NXTGRP,
		// and TXTOUT, its end, is two words behind NXTGRP. The HUD placement treats a string as one piece (see text_begin).
		if (i >= 24 && c[i] == 0x18190019u && c[i + 1] == 0x04F9FFE0u && c[i + 2] == 0x6A060002u && c[i + 3] == 0x18190019u && c[i + 4] == 0x0CC02201u &&
		    c[i + 5] == 0x0848C200u && c[i + 6] == 0x09880019u && c[i - 1] == 0x18020000u && (c[i - 19] & 0xffff0000u) == 0x6A200000u && text_pc == ~0u)
		{
			text_pc = i;
			textend_pc = (i - 19) + 3 + (c[i - 19] & 0xffff) + 2;
		}
		// PLYRSPIN (COLLA.ASM SPINROT): another car has hit the player's car.
		//   CMPI (PLYCAR),AR1 / BNE DRONESPIN / CALL BEHINDCK / CMPF 50,R3 / BGT +3
		// At the CALL: AR0 = the other car, AR1 = the player's car, AR5 = its car block, R3 = closing speed, R0 = turn to give.
		if ((c[i] & 0xffff0000u) == 0x04A90000u && (c[i + 1] & 0xffff0000u) == 0x6A060000u && (c[i + 2] & 0xff000000u) == 0x62000000u &&
		    c[i + 3] == 0x04635480u && c[i + 4] == 0x6A090003u && carhit_pc == ~0u)
			carhit_pc = i + 2;
		// end of UNFOLDMAP (MAP.ASM), the road map is open: LDI map1_p,R0 / LDI map1_p,R1 / CALL PAL_OVERWRITE /
		//   LDI *+AR7(MAP1OBJ),AR0 / LDI *+AR0(OFLAGS),R0 / ANDN O_1PAL,R0 / STI R0,*+AR0(OFLAGS)
		if ((c[i] & 0xffff0000u) == 0x08600000u && c[i + 1] == (0x08610000u | (c[i] & 0xffff)) && (c[i + 2] & 0xff000000u) == 0x62000000u &&
		    (c[i + 3] & 0xffffff00u) == 0x08480700u && c[i + 4] == 0x0840000Eu && c[i + 6] == 0x1540000Eu && mapfull_pc == ~0u)
			mapfull_pc = i;
		// WRECKST (RACER.ASM): LDF -60,R0 / STF R0,*+AR4(OVELY) / LDI 1,R0 / STI R0,(WRECKFLG) / LDI 0,R0 / STI R0,*+AR5(CARSHAD)
		if (c[i] == 0x07605900u && c[i + 1] == 0x14400412u && c[i + 2] == 0x08600001u && (c[i + 3] & 0xffff0000u) == 0x15200000u &&
		    c[i + 4] == 0x08600000u && c[i + 5] == 0x15400541u && m_wreck_addr == 0)
			m_wreck_addr = c[i + 3] & 0xffff;
		// the watchdog in the vblank interrupt: ... ADDI 1,R0 / CMPI 300,R0 / BLE ok / BU error. The main loop did not get to
		// its process dispatch for 300 vblanks: it hangs. (Only counted and, with the jump trace on, reported.)
		if (c[i] == 0x02600001u && c[i + 1] == 0x04E0012Cu && (c[i + 2] & 0xffff0000u) == 0x6A080000u && wdog_pc == ~0u)
			wdog_pc = i + 3;
		// DRONE_VS_DEBRIS / DRONE_VS_SIGN: LDI (ROAD_DEBRISI),AR1 / BU +1 / LDI (SIGN_LISTI),AR1 / LDI (CAR_LIST),R0 / LDI R0,AR0 / RETSEQ
		if ((c[i] & 0xffff0000u) == 0x08290000u && c[i + 1] == 0x6A000001u && (c[i + 2] & 0xffff0000u) == 0x08290000u &&
		    (c[i + 3] & 0xffff0000u) == 0x08200000u && c[i + 4] == 0x08080000u && c[i + 5] == 0x78850000u && debris_ptr == 0)
			debris_ptr = c[i] & 0xffff;
		// OBJ_FREE: PUSH R0 / LDI (OFREE),R0 / STI R0,*AR2 / STI AR2,(OFREE)  -> head of the free object list
		if (c[i] == 0x0F200000u && (c[i + 1] & 0xffff0000u) == 0x08200000u && c[i + 2] == 0x1540C200u &&
		    (c[i + 3] & 0xffff0000u) == 0x152A0000u && (c[i + 1] & 0xffff) == (c[i + 3] & 0xffff) && m_ofree_addr == 0)
			m_ofree_addr = c[i + 1] & 0xffff;
	}
	if (routine_tab == 0 || routine_tab + 46 >= c.size()) routine_pc = ~0u;
	if (sync_pc == ~0u && sort_top == ~0u && dact_pc == ~0u && snd_pc == ~0u && objinit_pc == ~0u && routine_pc == ~0u)
		return;
	m_cpu->hook_pc[0] = sync_pc;
	m_cpu->hook_pc[1] = sort_entry;
	m_cpu->hook_pc[2] = sort_top;
	m_cpu->hook_pc[3] = dact_pc;
	m_cpu->hook_pc[4] = snd_pc;
	m_cpu->hook_pc[5] = objinit_pc;
	m_cpu->hook_pc[6] = routine_pc;
	m_cpu->hook_pc[7] = wdog_pc;
	m_cpu->hook_pc[8] = palq_pc;
	m_cpu->hook_pc[9] = hit_pc;
	m_cpu->hook_pc[10] = text_pc;
	m_cpu->hook_pc[11] = textend_pc;
	m_cpu->hook_pc[12] = carhit_pc;
	m_cpu->hook_pc[13] = mapfull_pc;
	m_cpu->hook_pc[14] = m_mwait0_pc ? m_mwait0_pc : ~0u;   // the frame governor (the native schedule answers it)
	// a frame per vblank (native_rate): where a process goes to sleep, where one is run, where the dispatcher is done.
	// Set whether the option is on or not: a recompiled module is made with the hooks of its run.
	m_nr_sleep_pc = usa_label("PRC_SLEEP") ? usa_label("PRC_SLEEP") : ~0u;
	m_nr_exec_pc = usa_label("EXEC") ? usa_label("EXEC") : ~0u;
	m_nr_done_pc = usa_label("DISPPRCX") ? usa_label("DISPPRCX") : ~0u;
	if (m_nr_sleep_pc == ~0u || m_nr_exec_pc == ~0u || m_nr_done_pc == ~0u || !m_framrate_addr) m_nr_sleep_pc = m_nr_exec_pc = m_nr_done_pc = ~0u;
	m_cpu->hook_pc[28] = m_nr_sleep_pc;
	m_cpu->hook_pc[29] = m_nr_exec_pc;
	m_cpu->hook_pc[30] = m_nr_done_pc;
	m_nr_factor = 1;
	nr_find_sites();
	if (native_rate_fast.empty() && m_nr_sleep_pc != ~0u)
	{
		// The processes that run every frame: the ones that move what is on the road, each a "SLEEP 1" loop (the address
		// is the one after the call; ROM 4.4 / 4.5, found with the source's labels). Their steps are scaled by NFRAMES, or
		// corrected where they are not (nr_find_sites). Not here, so at the game's own pace: what counts its steps in calls
		// and is only to be seen - sparks (SMOKE.ASM SPARK_PROC), a shaking tree (COLLA.ASM TREESHAK), a falling coconut
		// (DRONES.ASM DROPLP), the helicopter (CHOPPER.ASM: FSL_MOVE moves by a speed a call). The tyre smoke is here
		// again (12 December 2026), with its steps corrected: at the game's pace its puffs behind the car were cut flat
		// at every other vblank.
		static const uint32_t fast[] = {
			0x2982, 0x2B60,                                   // PLYR.ASM: the player's car
			0x51E6, 0x5218, 0x5244, 0x5249, 0x5260,           // RACER.ASM: the opponents
			0x6645, 0x667D, 0x67D6,                           // DRONES.ASM: traffic
			0xA42E, 0xA518, 0xA532, 0x98BB, 0x990C,           // SIGMA.ASM, RHO.ASM: traffic of the other kinds
			0xA722, 0xA757,                                   // COMMDRNE.ASM: the other cabinets' cars
			0x8FD4, 0x9066, 0x9069,                           // UTIL.ASM: a car's body and wheels (CARSLP), SCAN_OBJECTS
			0x84FF,                                           // SMOKE.ASM: the tyre smoke (SMOKE_PROC, KLUDGE_MO)
			0x2380, 0x23AC, 0x24CE, 0x2542, 0x254E, 0x2586,   // COLLA.ASM: what a collision sends flying
			0x6A19, 0x6A33, 0x6A4E, 0x6AF6, 0x6B41, 0x6BC8, 0x6C08, 0x6C3A, 0x6C61,   // ROADKILL.ASM: animals
			0x9C14, 0x9C66, 0x9CD2, 0x9CDC, 0x9D09,           // RROAD.ASM: the train
		};
		for (uint32_t w : fast)
			if (w >= 2 && w < m_ram0.size() && m_ram0[w - 1] == (0x62000000u | m_nr_sleep_pc)) native_rate_fast.push_back(w);
		std::sort(native_rate_fast.begin(), native_rate_fast.end());
	}
	m_sync_in_addr = m_framrate_addr ? m_framrate_addr - 1 : 0; m_sync_rate_addr = m_framrate_addr; m_sync_rate_imm = 0;
	m_sync_ready = m_mwait0_pc && m_framrate_addr && m_idle_flag_addr;
	// the ending's state (io_read, FIFO_STATUS): CLINTON_SHOW begins LDI RM_SINGLE,R0 / STI R0,@RACE_MODE, and after the
	// hot tub scene it sets BONUS_WAVE to 15 (LDI 15,R0 / STI R0,@BONUS_WAVE)
	m_usa_wave_addr = m_usa_rmode_addr = 0;
	if (const uint32_t cs = usa_label("CLINTON_SHOW"); cs && m_framrate_addr && cs + 120 < m_ram0.size() && m_ram0[cs] == 0x08600002u && (m_ram0[cs + 1] & 0xffff0000u) == 0x15200000u)
		for (uint32_t i = cs + 2; i < cs + 120; i++)
			if (m_ram0[i] == 0x0860000Fu && (m_ram0[i + 1] & 0xffff0000u) == 0x15200000u)
			{
				m_usa_rmode_addr = m_ram0[cs + 1] & 0xffff; m_usa_wave_addr = m_ram0[i + 1] & 0xffff;
				break;
			}
	if (std::getenv("USAHOOK_LOG")) std::fprintf(stderr, "USA ending: BONUS_WAVE %04X, RACE_MODE %04X%c", m_usa_wave_addr, m_usa_rmode_addr, 10);
	// The native schedule's other waits, by their names in the source. MWAIT and C_WAIT: until the interrupt has swapped
	// the pages (CLEARRDY). COMM_MASTER's WTLPMI: the link's answer or a number of vblanks (the branch back, 11 words on).
	const uint32_t mwait_pc = usa_label("MWAIT") ? usa_label("MWAIT") : ~0u, cwait_pc = usa_label("C_WAIT") ? usa_label("C_WAIT") : ~0u;
	const uint32_t commw_pc = usa_label("WTLPMI") ? usa_label("WTLPMI") + 11 : ~0u;
	// COMM_HOLDFORA2D: until the interrupts of the A-D converter have read all three pedals and the wheel (RDPOT 3)
	const uint32_t a2d_pc = usa_label("COMM_HOLDFORA2D") ? usa_label("COMM_HOLDFORA2D") : ~0u;
	m_cpu->hook_pc[18] = a2d_pc;
	m_cpu->hook_pc[15] = mwait_pc;
	m_cpu->hook_pc[16] = cwait_pc;
	m_cpu->hook_pc[17] = commw_pc;
	m_moveloop_pc = usa_label("MOVELOOP") ? usa_label("MOVELOOP") : ~0u;   // (the drive out of the garage: see run_frame)
	m_cpu->hook_pc[22] = m_moveloop_pc;
	// subpixel, the backdrop (usa_backdrop_shift): the two places that make the heading a whole number of pixels - for
	// the sky's tiles (STF R2,(heading) / MPYF (factor),R2 / FIX R2,R2 / CMPI) and, later in the routine, for the
	// ground's (LDF (heading),R2 / MPYF (factor),R2 / FIX R2,R2 / LDIU 0,DP / CMPI)
	m_bd_fix_pc = ~0u; m_usa_bd_lo = m_usa_bd_hi = 0; m_bd_frac = 0.0f;
	uint32_t usa_bd_first = ~0u;
	if (subpixel && !m_world && !m_offroad)
	{
		for (uint32_t i = 0x200; i + 4 < 0x20000 && m_bd_fix_pc == ~0u; i++)
			if ((c[i] & 0xffff0000u) == 0x07220000u && (c[i + 1] & 0xffff0000u) == 0x0A220000u && c[i + 2] == 0x05020002u && c[i + 3] == 0x50700000u && (c[i + 4] & 0xffff0000u) == 0x04A20000u)
			{ m_bd_fix_pc = i + 2; m_usa_bd_lo = i - 0x1A8; m_usa_bd_hi = i + 0x62; }
		for (uint32_t i = m_usa_bd_lo; m_usa_bd_lo && i + 3 < m_bd_fix_pc && usa_bd_first == ~0u; i++)
			if ((c[i] & 0xffff0000u) == 0x14220000u && (c[i + 1] & 0xffff0000u) == 0x0A220000u && c[i + 2] == 0x05020002u && (c[i + 3] & 0xffff0000u) == 0x04A20000u) usa_bd_first = i + 2;
	}
	m_cpu->hook_pc[26] = m_bd_fix_pc;
	m_cpu->hook_pc[27] = usa_bd_first;
	// Widescreen: the polygon clipper drops a polygon, and every piece it cuts one into, whose four corners are all left
	// of x = 0 (see setup_world_feedback_hooks: the code is the same word for word, and so is the hook). Until 28
	// November 2026 only Cruis'n World had it: in Cruis'n USA the verge beside the road was missing in the left margin
	// in every fourth picture of a drive, and the blue backdrop showed there, at the bottom edge beside the car (the
	// user: "blaue Sachen auf Hoehe des Autos, am unteren Bildschirmrand").
	uint32_t clipl_pc[2] = {~0u, ~0u};
	if (rom_patches.wide_margin > 0 || wide_live)
		for (uint32_t i = 0; i + 4 < 0x20000 && clipl_pc[1] == ~0u; i++)
			if (c[i] == 0x21E040C0u && c[i + 1] == 0x02C00004u && c[i + 2] == 0x02C00006u && (c[i + 3] & 0xffff0000u) == 0x6A270000u)
				clipl_pc[clipl_pc[0] == ~0u ? 0 : 1] = i + 3;
	m_cpu->hook_pc[19] = clipl_pc[0];
	m_cpu->hook_pc[20] = clipl_pc[1];
	const uint32_t clipl0 = clipl_pc[0], clipl1 = clipl_pc[1];
	// Widescreen: the test that leaves out an object beside or below the picture (DIRQ; rom_patches' widescreen() adds
	// the margin to the radius there). It takes the sphere around the object as large on the screen as it is at the
	// depth of its middle:
	//     D7 MPYF3 scale,*AR6,R3 (y) / ADDF3 R3,R4,R2 / ADDF (half height),R2 / BLTD out (above) / [ADDF margin,R4] /
	//     SUBF R4,R3 / CMPF (half height),R3 / DE BGTD out (below) / the same with *-AR6(1) (x) and the half width:
	//     E2 BLTD out (left), E6 BGTD out (right)
	// For a long piece of verge beside the camera that is wrong: its middle is next to the car, where 1/z is large,
	// and so the sphere seems to end far outside the picture - but the piece reaches ahead, and what lies ahead is
	// nearer to the picture's middle. On the cabinet the missing part was beyond the screen's edge; in the margins of
	// the wide picture the verge beside the road was gone and the blue backdrop showed, at the bottom edge beside the
	// car, in every fourth picture of a drive (the user, 28 November 2026). Where one of these three tests says "out",
	// a hook asks again with the scale at the sphere's far end, where its edge towards the picture is nearest to it.
	uint32_t side_pc = ~0u, side_max = 0x1387;
	if (rom_patches.wide_margin > 0 || wide_live)
		for (uint32_t i = 12; i + 14 < 0x20000 && side_pc == ~0u; i++)
			if (c[i] == 0x01A20054u && (c[i + 1] & 0xffff0000u) == 0x6A270000u && c[i + 3] == 0x17830004u && c[i + 4] == 0x04230054u && (c[i + 5] & 0xffff0000u) == 0x6A290000u &&
			    c[i + 8] == 0x01A20053u && (c[i + 9] & 0xffff0000u) == 0x6A270000u && c[i + 12] == 0x04230053u && (c[i + 13] & 0xffff0000u) == 0x6A290000u &&
			    (c[i - 9] & 0xffff0000u) == 0x04E30000u && c[i - 6] == 0x022B0052u)
			{
				side_pc = i;
				side_max = c[i - 9] & 0xffffu;   // (CMPI last,R3: the 1/z table's last index)
			}
	m_cpu->hook_pc[21] = side_pc != ~0u ? side_pc + 5 : ~0u;
	m_cpu->hook_pc[23] = side_pc != ~0u ? side_pc + 9 : ~0u;
	m_cpu->hook_pc[24] = side_pc != ~0u ? side_pc + 13 : ~0u;
	if (std::getenv("USAHOOK_LOG")) std::fprintf(stderr, "USA hooks: left edge of the clipper %06X %06X, objects beside the picture %06X%c", clipl0, clipl1, side_pc, 10);
	m_intro_target = false;
	// every place the source names in the code is translated before the program runs (tms320c3x_device::jit_precompile)
	m_cpu->jit_leaders.clear();
	if (m_rom_version == "4.5" || m_rom_version == "4.4")
		for (const UsaLabel &l : usa_labels) if (l.code) m_cpu->jit_leaders.push_back(l.addr);
	// (the routine that draws the 3D world: DIRQ, called once from the main loop - see tween_find)
	m_tw_entry = usa_label("DIRQ") ? usa_label("DIRQ") : ~0u;
	proj_find_loops();
	m_cpu->refresh_hooks();
	m_zsort_first = true;
	m_cpu->on_hook = [this, usa_bd_first, sync_pc, sort_entry, sort_top, dact_pc, dact_skip, snd_pc, objinit_pc, ofreecnt, debris_ptr, routine_pc, routine_tab, wdog_pc, palq_pc, palq_free, palq_active, hit_pc, text_pc, textend_pc, carhit_pc, mapfull_pc, mwait_pc, cwait_pc, commw_pc, a2d_pc, clipl0, clipl1, side_pc, side_max]() -> bool {
		uint32_t pc = m_cpu->pc();
		if (const int tw = tween_hook(pc)) return tw == 2;
		if (proj_loop_hook(pc)) return false;
		if (side_pc != ~0u && (pc == side_pc + 5 || pc == side_pc + 9 || pc == side_pc + 13))
		{
			// (ST: N 8, Z 4. BLTD goes on N, BGTD on neither N nor Z.)
			const uint32_t st = m_cpu->reg(21);
			if (rom_patches.wide_margin <= 0) return false;   // (wide_live at 4:3)
			const bool left = pc == side_pc + 9;
			if (left ? !(st & 8u) : (st & 0xCu) != 0) return false;   // (the game keeps the object)
			const uint32_t at = m_cpu->reg(14);
			const double margin = double(rom_patches.wide_margin), scale = m_cpu->reg_float(1);
			if (!(scale > 0)) return false;
			const double radius = (m_cpu->reg_float(4) - margin) / scale, z = c3x_to_double(ram_peek(at + 1));
			const int idx = std::clamp(int(std::floor(std::max(0.0, z + radius))) >> 4, 0, int(side_max));
			const double far_scale = c3x_to_double(mem_peek(m_ram0[0x52] + uint32_t(idx)));
			if (!(far_scale > 0) || !(far_scale < scale)) return false;
			bool keep;
			if (pc == side_pc + 5) keep = (c3x_to_double(ram_peek(at)) - radius) * far_scale <= c3x_to_double(m_ram0[0x54]);
			else if (left) keep = (c3x_to_double(ram_peek(at - 1)) + radius) * far_scale + c3x_to_double(m_ram0[0x53]) + margin >= 0;
			else keep = (c3x_to_double(ram_peek(at - 1)) - radius) * far_scale - margin <= c3x_to_double(m_ram0[0x53]);
			if (keep) m_cpu->set_reg(21, left ? st & ~8u : st | 4u);
			return false;
		}
		if (pc == clipl0 || pc == clipl1)
		{
			const uint32_t st = m_cpu->reg(21);
			if (st & 8u)   // all four x negative
			{
				const uint32_t a = m_cpu->reg(8);
				const int32_t m = -int32_t(rom_patches.wide_margin);
				if (int32_t(ram_peek(a)) >= m || int32_t(ram_peek(a + 2)) >= m || int32_t(ram_peek(a + 4)) >= m || int32_t(ram_peek(a + 6)) >= m)
					m_cpu->set_reg(21, st & ~8u);
			}
			return false;
		}
		if (pc == m_moveloop_pc) { m_intro_target = true; return false; }
		if (pc == m_mwait0_pc) return steady_cadence == 3 && m_sync_chunk > 0 && sync_governor();
		if (pc == m_nr_sleep_pc || pc == m_nr_exec_pc || pc == m_nr_done_pc)
		{
			// a frame per vblank (native_rate, midvunit.h). NFRAMES lies two words before FRAMRATE.
			if (m_nr_factor <= 1) return false;
			if (pc == m_nr_done_pc) { m_ram0[m_framrate_addr - 2] = 1; return false; }
			// PRC_SLEEP: the wake address is the call's return address on the stack. EXEC: the process in AR7, PWAKE
			const uint32_t wake = pc == m_nr_sleep_pc ? ram_peek(m_cpu->reg(20)) : ram_peek(m_cpu->reg(15) + 2);
			const bool fast = std::binary_search(native_rate_fast.begin(), native_rate_fast.end(), wake);
			if (pc == m_nr_sleep_pc) { if (!fast) m_cpu->set_reg(10, m_cpu->reg(10) * m_nr_factor); }
			else
			{
				m_ram0[m_framrate_addr - 2] = fast ? 1 : m_nr_factor;
				if (native_rate_census) native_rate_sites[wake]++;
			}
			return false;
		}
		if (pc >= m_nr_site_lo && pc <= m_nr_site_hi)
			for (const NrSite &s : m_nr_sites) if (s.pc == pc) return nr_correct(s.kind);
		if (pc == mwait_pc || pc == cwait_pc)
		{
			if (steady_cadence != 3 || m_sync_chunk <= 0 || m_ram0[m_idle_flag_addr] == 0) return false;
			sync_hold();
			m_cpu->skip_rest_of_slice();
			return true;
		}
		if (pc == a2d_pc)
		{
			if (steady_cadence != 3 || m_sync_chunk <= 0 || m_ram0[m_ram0[pc] & 0xffff] == 3) return false;
			sync_hold();
			m_cpu->skip_rest_of_slice();
			return true;
		}
		if (pc == commw_pc)
		{
			// one pass of the loop per vblank: held here, and let through once when the program comes back
			if (steady_cadence != 3 || m_sync_chunk <= 0) return false;
			if (m_sync_passed) { m_sync_passed = false; return false; }
			m_sync_passed = true;
			sync_hold();
			m_cpu->skip_rest_of_slice();
			return true;
		}
		if (pc == mapfull_pc)
		{
			m_map_full = true;
			if (debug_routines) std::fprintf(stderr, "MAPFULL frame %llu (mode %X)\n", (unsigned long long)m_frame_count, m_ram0[0xC8F5]);
			return false;
		}
		if (pc == text_pc) { text_begin(); return false; }
		if (pc == textend_pc) { m_text_on = false; return false; }
		if (pc == carhit_pc)
		{
			auto rd = [&](uint32_t a) -> uint32_t {
				if (a < m_ram0.size()) return m_ram0[a];
				if (a >= 0x400000 && a - 0x400000 < m_ram1.size()) return m_ram1[a - 0x400000];
				return 0;
			};
			// where the other car is, seen from the player's car: the game's velocity is (cos, sin)(rot + pi/2) * speed in x, z
			const uint32_t other = m_cpu->reg(8), me = m_cpu->reg(9), blk = m_cpu->reg(13);
			const double dx = c3x_to_double(rd(other + 1)) - c3x_to_double(rd(me + 1)), dz = c3x_to_double(rd(other + 3)) - c3x_to_double(rd(me + 3));
			const double yrot = c3x_to_double(rd(blk + 44)) + 1.5707963, fx = std::cos(yrot), fz = std::sin(yrot), len = std::max(1.0, std::hypot(dx, dz));
			m_car_hit[0] = float(m_cpu->reg_float(3));
			m_car_hit[1] = float(m_cpu->reg_float(0));
			m_car_hit[2] = float((dx * fx + dz * fz) / len);
			// (with its sign: the game's angles grow to the left, its left is the front turned by +90 degrees, (-fz, fx); so
			// the cross product is positive with the other car on the right. Telemetry takes side and amount apart.)
			m_car_hit[3] = float((dx * fz - dz * fx) / len);
			m_car_hits++;
			if (debug_routines) std::fprintf(stderr, "CARHIT frame %llu closing %.1f turn %+.3f long %+.2f lat %+.2f (+ right)\n", (unsigned long long)m_frame_count, m_car_hit[0], m_car_hit[1], m_car_hit[2], m_car_hit[3]);
			return false;
		}
		if (pc == hit_pc)
		{
			auto rd = [&](uint32_t a) -> uint32_t {
				if (a < m_ram0.size()) return m_ram0[a];
				if (a >= 0x400000 && a - 0x400000 < m_ram1.size()) return m_ram1[a - 0x400000];
				return 0;
			};
			const uint32_t car = m_cpu->reg(8), obj = m_cpu->reg(9);
			if (rd(car + 0x1B) != m_ram0[0xE8A8] || m_ram0[0xE8A8] == 0) return false;   // not the player's car (OCARBLK != PLYCBLK)
			// an object stays in contact for several frames (a barrel flying along with the car): count it once
			for (int k = 0; k < 8; k++)
				if (m_hit_obj[k] == obj && m_frame_count - m_hit_frame[k] < 40) { m_hit_frame[k] = m_frame_count; return false; }
			m_hit_obj[m_hit_next] = obj; m_hit_frame[m_hit_next] = m_frame_count; m_hit_next = (m_hit_next + 1) & 7;
			const uint32_t id = rd(obj + 0xF), type = id & 0xF0, sub = id & 0xF;
			if (debug_routines) std::fprintf(stderr, "HIT frame %llu obj %06X id %04X\n", (unsigned long long)m_frame_count, obj, id);
			if (type == 0x60) return false;                                     // TSC_IGNORE
			if ((id & 0xFF0) == 0x750) m_obj_hits[sub == 3 ? 0 : 3]++;           // road kill: flying parts are light, the animal itself is heavy
			else if (type == 0x30) m_obj_hits[1]++;                              // TSC_FLYING: barrels, barriers, cones, mail boxes
			else if (type == 0x20) m_obj_hits[sub == 1 ? 0 : 1]++;               // TSC_RUNOVER: sage brush is light; signs, posts, lamps, small trees
			else m_obj_hits[4]++;                                                // immobile / hard: trees, poles, walls of rock
			return false;
		}
		if (pc == palq_pc)
		{
			if (m_ram0[palq_free] != 0) return false;
			palette_queue_overflows++;
			auto rd = [&](uint32_t a) -> uint32_t {
				if (a < m_ram0.size()) return m_ram0[a];
				if (a >= 0x400000 && a - 0x400000 < m_ram1.size()) return m_ram1[a - 0x400000];
				if (a >= 0xC00000 && a - 0xC00000 < m_rom.size()) return m_rom[a - 0xC00000];
				if (a >= 0x809000 && a < 0x80A000) return m_iram_page[a - 0x809000];
				return 0;
			};
			// like PAL_XFER, but all of the queue: newest block first; a negative count marks a packed palette (two colours per word)
			uint32_t blk = m_ram0[palq_active];
			for (int guard = 0; blk && blk < m_ram0.size() - 4 && guard < 200; guard++)
			{
				const uint32_t next = m_ram0[blk];
				uint32_t src = m_ram0[blk + 1], dst = m_ram0[blk + 2];
				const uint32_t count = m_ram0[blk + 3];
				if (count & 0x80000000u)
					for (uint32_t n = (count << 1) >> 2; n > 0 && n <= 256; n--) { const uint32_t w = rd(src++); bus_write(dst++, w); bus_write(dst++, w >> 16); }
				else
					for (uint32_t n = count; n > 0 && n <= 512; n--) bus_write(dst++, rd(src++));
				m_ram0[blk] = m_ram0[palq_free];   // back onto the free list
				m_ram0[palq_free] = blk;
				blk = next;
			}
			m_ram0[palq_active] = 0;
			return false;
		}
		if (pc == wdog_pc)
		{
			watchdog_resets++;
			if (m_cpu->trace_jumps)
			{
				std::fprintf(stderr, "WATCHDOG at frame %llu, mode %X: the main loop hangs. Jumps before the reset:\n", (unsigned long long)m_frame_count, m_ram0[0xC8F5]);
				m_cpu->trace_dump(400);
			}
			return false;
		}
		if (pc == routine_pc)
		{
			const uint32_t target = m_cpu->reg(8);   // AR0 = the routine about to be called
			int idx = -1;
			for (int k = 1; k < 46; k++) if (m_ram0[routine_tab + uint32_t(k)] == target) { idx = k; break; }
			if (debug_routines) std::fprintf(stderr, "ROUTINE %d at frame %llu (mode %X)%s\n", idx, (unsigned long long)m_frame_count, m_ram0[0xC8F5], m_tower_armed ? " tower armed" : "");
			if (idx == 13) m_tower_armed = true;        // towers red (again): the first bridge is ahead
			else if (idx == 12) m_tower_armed = false;  // the game repaints them itself
			else if ((idx == 17 || idx == 11) && m_tower_armed && rom_patches.draw_distance_pct > 100)
			{
				// leaving the first bridge: do BRIDGE_OFF's work here and let the game call TOWER_PAL_LD instead
				m_tower_armed = false;
				const uint32_t boff = m_ram0[routine_tab + 17];
				if ((m_ram0[boff] & 0xffff0000u) == 0x08200000u && (m_ram0[boff + 1] & 0xffff0000u) == 0x03600000u)
				{
					m_ram0[m_ram0[boff] & 0xffff] &= ~(m_ram0[boff + 1] & 0xffff);   // _MODE &= ~MBRIDGE
					m_cpu->set_reg(8, m_ram0[routine_tab + 12]);
				}
			}
			return false;
		}
		if (pc == objinit_pc)
		{
			auto wr = [&](uint32_t a, uint32_t v) {
				if (a >= 0x400000 && a - 0x400000 < m_ram1.size()) m_ram1[a - 0x400000] = v;
				else if (a < m_ram0.size()) m_ram0[a] = v;
			};
			if (debris_ptr) wr(m_ram0[debris_ptr], 0);   // ROAD_DEBRIS = empty: its objects no longer exist
			m_finish_loaded = false;                       // a new scene: no section of it is active yet
			if (rom_patches.draw_distance_pct <= 100) return false;
			// AR0 = last object of the array; the next instruction ends the list at AR0. Link the extra objects behind it and
			// let the game end the list at the last extra one instead.
			constexpr uint32_t OBJSIZ = 0x22, BASE = 0x420000;
			const uint32_t n = uint32_t(m_ram1.size() - 0x20000) / OBJSIZ;
			uint32_t last = m_cpu->reg(8);
			for (uint32_t k = 0; k < n; k++)
			{
				const uint32_t a = BASE + k * OBJSIZ;
				wr(last, a);
				last = a;
			}
			m_cpu->set_reg(8, last);
			if (ofreecnt) m_ram0[ofreecnt] += n;
			return false;
		}
		if (pc == snd_pc)
		{
			// sound index (SNDTAB.EQU) that only the player's car triggers: PLYR.ASM CURBCOLP (objects are counted at the collision
			// routine itself, see hit_pc)
			switch (m_cpu->reg(10))   // AR2
			{
			case 498: case 501: case 504: m_obj_hits[2]++; break;             // WALLHITA..C: the car is thrown back off the edge of the world
			default: break;
			}
			return false;
		}
		if (pc == dact_pc)
		{
			// R0 = distance to the next section to activate, AR0 = its entry in the track table (routine index in bits 16..23).
			// hold the next section back while the section table is nearly full or the object pool runs low
			// (a section brings up to a few hundred objects; running out makes the game reset)
			bool hold = m_ram0[m_dgroup_count_addr] >= 16;
			// The legs of the trip follow each other in the track table, each with its own set of palettes, which is loaded
			// when the leg starts. Sections behind the finish line belong to the next leg: created before its palettes are
			// loaded they stop the game (OBJ_GETE: "CALL PAL_FIND / BC $", then the watchdog resets the board). The original
			// only gets 80000 units past the finish, where the data still uses the current leg's palettes, so behind the finish
			// (routines 32..45 BONUS1..14 and 19 END_OF_GAME) the original activation distance applies.
			{
				const uint32_t entry = m_cpu->reg(8);
				const uint32_t w = entry < m_ram0.size() ? m_ram0[entry] : (entry >= 0xC00000 && entry - 0xC00000 < m_rom.size()) ? m_rom[entry - 0xC00000] : 0;
				const uint32_t routine = (w >> 16) & 0xff;
				const double dist = m_cpu->reg_float(0);
				if (m_finish_loaded && dist > 80000.0) hold = true;
				// The game decides by the straight-line distance, but the tracks are not laid out as one world: US 101 winds
				// round in a loop of eight sections and comes back over its own road, a thousand units higher. Section 206 lies
				// on top of section 200. The original never has both loaded, since only 80000 units are ever there. Loaded
				// four times as far, the ground and the hills of the later section stand on the road being driven. So the
				// distance along the track has to be within the draw distance as well: from the camera to the anchor of the
				// section after the one the car is on, then anchor to anchor up to the new section. On a straight track that
				// is the same as the straight-line distance.
				if (!hold && rom_patches.draw_distance_pct > 100 && m_campos_ptr_addr && m_dgroups_ptr_addr)
				{
					auto rd = [&](uint32_t a) -> uint32_t {
						if (a < m_ram0.size()) return m_ram0[a];
						if (a >= 0x400000 && a - 0x400000 < m_ram1.size()) return m_ram1[a - 0x400000];
						if (a >= 0xC00000 && a - 0xC00000 < m_rom.size()) return m_rom[a - 0xC00000];
						if (a >= 0x809000 && a < 0x80A000) return m_iram_page[a - 0x809000];   // the camera position is in on-chip RAM
						return 0;
					};
					const uint32_t groups = m_ram0[m_dgroup_count_addr], cam = m_ram0[m_campos_ptr_addr], tab = m_ram0[m_dgroups_ptr_addr];
					if (groups >= 1 && groups <= 20)
					{
						const double cx = c3x_to_double(rd(cam)), cz = c3x_to_double(rd(cam + 2));
						double ax[21], az[21];
						for (uint32_t g = 0; g < groups; g++)
						{
							const uint32_t bin = rd(tab + g * 5 + 1);
							ax[g] = c3x_to_double(rd(bin + 1)); az[g] = c3x_to_double(rd(bin + 3));
						}
						ax[groups] = c3x_to_double(rd(entry + 1)); az[groups] = c3x_to_double(rd(entry + 3));
						// the section the car is on: that of the nearest road piece (PLYCBLK -> CARTRAK -> OUSR1 >> 8); without a
						// car (attract mode) the first section whose successor's anchor is still ahead, i.e. the nearest anchor
						int own = -1;
						if ((m_ram0[0xC8F5] & 0xf) == 4)
						{
							const uint32_t blk = m_ram0[0xE8A8], piece = blk ? rd(blk + 55) : 0;
							if (piece)
							{
								const uint32_t idx = rd(piece + 0x1E) >> 8;
								for (uint32_t g = 0; g < groups; g++) if (rd(tab + g * 5 + 4) == idx) { own = int(g); break; }
							}
						}
						if (own < 0)
						{
							double nearest = 1e30;
							for (uint32_t g = 0; g < groups; g++)
							{
								const double d = std::hypot(ax[g] - cx, az[g] - cz);
								if (d < nearest) { nearest = d; own = int(g); }
							}
						}
						double path = std::hypot(ax[own + 1] - cx, az[own + 1] - cz);
						for (uint32_t g = uint32_t(own) + 1; g < groups; g++) path += std::hypot(ax[g + 1] - ax[g], az[g + 1] - az[g]);
						if (path > 80000.0 * double(rom_patches.draw_distance_pct) / 100.0 * 1.25) hold = true;
						// ...and the loop is short (seven sections round), so even within that distance the track is back at the
						// car: a section that is much nearer in a straight line than along the road has curled back towards
						// the camera and waits until the car has gone far enough round to see it from the other side
						if (path > 100000.0 && dist < path * 0.6) hold = true;
						if (debug_routines && (m_frame_count % 120) == 0)
							std::fprintf(stderr, "DACT frame %llu groups %u own %d path %.0f straight %.0f hold %d mode %X\n", (unsigned long long)m_frame_count, groups, own, path, dist, int(hold), m_ram0[0xC8F5]);
					}
				}
				if (!hold && ((routine >= 32 && routine <= 45) || routine == 19)) m_finish_loaded = true;   // this section may load
			}
			if (!hold && m_ofree_addr)
			{
				int n = 0;
				uint32_t o = m_ram0[m_ofree_addr];
				while (o && n < 600)
				{
					uint32_t next;
					if (o < m_ram0.size()) next = m_ram0[o];
					else if (o >= 0x400000 && o - 0x400000 < m_ram1.size()) next = m_ram1[o - 0x400000];
					else break;
					o = next;
					n++;
				}
				hold = n < 500;
			}
			if (hold) { m_cpu->set_pc(dact_skip); return true; }
			return false;
		}
		if (pc == m_bd_fix_pc || pc == usa_bd_first) { const double v = m_cpu->reg_float(2); m_bd_frac = float(v - std::floor(v)); return false; }
		if (pc == sync_pc)
		{
			// R0 still equals the polled word: nothing changes until the next interrupt
			if (m_ram0[m_idle_sync_addr] == m_cpu->reg(0))
			{
				sync_hold();
				m_cpu->skip_rest_of_slice();
				return true;
			}
			return false;
		}
		if (pc == sort_entry)
		{
			m_zsort_first = true;   // a new wait begins: the first pass must really run
			return false;
		}
		// loop top of the sorting wait: R6 is the "something was swapped" flag of the pass that just finished
		if (m_zsort_first)
		{
			m_zsort_first = false;
			return false;
		}
		if (m_cpu->reg(6) == 0 && m_ram0[m_idle_flag_addr] != 0)
		{
			sync_hold();
			m_cpu->skip_rest_of_slice();
			return true;
		}
		return false;
	};
}

#ifdef C3X_PROFILE
const uint64_t *MidVUnit::cpu_hits() const { return m_cpu->m_hits; }
uint32_t *MidVUnit::cpu_pc_hits(uint64_t **other) { if (other) *other = &m_cpu->m_pc_other; return m_cpu->m_pc_hits; }
uint64_t *MidVUnit::cpu_tag_hits(uint32_t tag_pc, uint32_t lo, uint32_t hi) { m_cpu->m_tag_pc = tag_pc; m_cpu->m_tag_lo = lo; m_cpu->m_tag_hi = hi; return m_cpu->m_tag_hits; }
#else
uint64_t *MidVUnit::cpu_tag_hits(uint32_t, uint32_t, uint32_t) { return nullptr; }
const uint64_t *MidVUnit::cpu_hits() const { return nullptr; }
uint32_t *MidVUnit::cpu_pc_hits(uint64_t **) { return nullptr; }
#endif

int MidVUnit::free_objects() const
{
	if (!m_ofree_addr) return -1;
	int n = 0;
	uint32_t o = m_ram0[m_ofree_addr];
	while (o && n < 5000)
	{
		if (o < m_ram0.size()) o = m_ram0[o];
		else if (o >= 0x400000 && o - 0x400000 < m_ram1.size()) o = m_ram1[o - 0x400000];
		else break;
		n++;
	}
	return n;
}
