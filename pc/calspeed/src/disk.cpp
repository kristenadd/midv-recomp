#include "disk.h"
#include "machine/chd_reader.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace cs {

std::string lower(std::string s) { for (char &c : s) if (c >= 'A' && c <= 'Z') c = char(c + 32); return s; }

Disk::Disk() = default;
Disk::~Disk() = default;

bool Disk::open(const std::string &path, std::string &err)
{
	namespace fs = std::filesystem;
	std::error_code ec;
	if (fs::is_directory(path, ec))
	{
		m_folder = path;
		for (const auto &e : fs::recursive_directory_iterator(path, ec))
			if (e.is_regular_file()) m_paths[lower(fs::relative(e.path(), path).generic_string())] = e.path().string();
		for (const auto &p : m_paths) m_names.push_back(p.first);
		std::sort(m_names.begin(), m_names.end());
		if (m_paths.empty()) { err = "no files in " + path; return false; }
		return true;
	}
	m_chd = std::make_unique<ChdReader>();
	if (!m_chd->open(path, err)) return false;
	uint8_t s[512];
	Bytes table;
	if (!sectors(1, 1, s) || rd32(s) != 0xfeedf00du || !contents(rd32(s + 0x44), table)) { err = "not the game's disk"; return false; }
	for (size_t i = 0; i + 4 <= table.size(); i += 4) m_table.push_back(rd32(&table[i]));
	walk(2, "", 0);
	if (m_files.empty()) { err = "no files on the disk"; return false; }
	return true;
}

bool Disk::sectors(uint32_t first, uint32_t count, uint8_t *dst) const
{
	std::lock_guard<std::mutex> g(m_lock); return m_chd->read_bytes(uint64_t(first) * 512, dst, size_t(count) * 512);
}

bool Disk::layout(uint32_t header, File &f) const
{
	uint8_t h[512]; f = {};
	if (!sectors(header, 1, h) || (rd32(h) != 0xf00dfaceu && rd32(h) != 0xc0edbabeu)) return false;
	f.size = rd32(h + 4); uint32_t left = f.size;
	for (int i = 0x18; i + 8 <= 512 && left; i += 8)
	{
		const uint32_t first = rd32(h + i), n = rd32(h + i + 4);
		if (!n || n > (512u << 20) / 512) break;
		const uint32_t b = std::min(left, n * 512); f.parts.push_back({first, b}); left -= b;
	}
	return !left;
}

uint32_t Disk::read_at(const File &f, uint32_t at, void *to, uint32_t n) const
{
	if (at >= f.size) return 0;
	n = std::min(n, f.size - at); uint8_t *out = static_cast<uint8_t *>(to);
	if (!f.path.empty())
	{
		FILE *h = std::fopen(f.path.c_str(), "rb"); if (!h) return 0;
		std::fseek(h, long(at), SEEK_SET); n = uint32_t(std::fread(out, 1, n, h)); std::fclose(h); return n;
	}
	uint32_t left = n; uint64_t start = 0;
	for (const auto &[first, bytes] : f.parts)
	{
		if (left && at < start + bytes)
		{
			const uint32_t in = uint32_t(at - start), k = std::min(left, bytes - in);
			std::lock_guard<std::mutex> g(m_lock); if (!m_chd->read_bytes(uint64_t(first) * 512 + in, out, k)) return n - left;
			out += k; at += k; left -= k;
		}
		start += bytes;
	}
	return n - left;
}

bool Disk::find(const std::string &name, File &f) const
{
	const std::string n = lower(name);
	if (m_folder.empty()) { const auto it = m_files.find(n); return it != m_files.end() && layout(it->second, f); }
	const auto it = m_paths.find(n); if (it == m_paths.end()) return false;
	std::error_code ec; f = {}; f.path = it->second; f.size = uint32_t(std::filesystem::file_size(f.path, ec)); return !ec;
}

bool Disk::contents(uint32_t header, Bytes &out) const
{
	File f; if (!layout(header, f) || f.size > 64u << 20) return false;   // (films; nothing the game loads whole)
	out.resize(f.size); return read_at(f, 0, out.data(), f.size) == f.size;
}

void Disk::walk(uint32_t number, const std::string &path, int depth)
{
	Bytes d;
	if (depth > 6 || size_t(number) * 3 >= m_table.size() || !contents(m_table[number * 3], d)) return;
	for (size_t p = 0; p + 5 <= d.size();)
	{
		const uint32_t n = d[p] | d[p + 1] << 8 | d[p + 2] << 16;
		const size_t len = d[p + 4];
		if (!n || !len || p + 5 + len > d.size()) break;
		const std::string name(reinterpret_cast<const char *>(&d[p + 5]), strnlen(reinterpret_cast<const char *>(&d[p + 5]), len));
		p += 5 + len;
		if (name == "." || name == ".." || size_t(n) * 3 >= m_table.size()) continue;
		uint8_t h[512];
		if (!sectors(m_table[n * 3], 1, h)) continue;
		// a folder's contents begin with entries, one of them its own "."
		const std::string full = path + lower(name);
		Bytes sub;
		bool folder = false;
		if (rd32(h + 4) < 0x10000 && name.find('.') == std::string::npos && contents(m_table[n * 3], sub))
			for (size_t q = 0; q + 7 <= sub.size() && !folder;)
			{
				const uint32_t m = sub[q] | sub[q + 1] << 8 | sub[q + 2] << 16;
				if (!m || !sub[q + 4]) break;
				folder = m == n && sub[q + 4] == 2 && sub[q + 5] == '.';
				q += 5 + sub[q + 4];
			}
		if (folder) walk(n, full + "/", depth + 1);
		else { m_files[full] = m_table[n * 3]; m_names.push_back(full); }
	}
}

bool Disk::exists(const std::string &name) const
{
	const std::string n = lower(name);
	return m_folder.empty() ? m_files.count(n) != 0 : m_paths.count(n) != 0;
}

std::vector<std::string> Disk::list(const std::string &folder, const std::string &end) const
{
	std::vector<std::string> r; const std::string f = lower(folder) + "/";
	for (const std::string &n : m_names)
		if (n.size() > f.size() + end.size() && !n.compare(0, f.size(), f) && n.find('/', f.size()) == std::string::npos && !n.compare(n.size() - end.size(), end.size(), end))
			r.push_back(n.substr(f.size()));
	return r;
}

bool Disk::read(const std::string &name, Bytes &out) const
{
	File f; if (!find(name, f) || f.size > 64u << 20) return false;
	out.resize(f.size); return read_at(f, 0, out.data(), f.size) == f.size;
}

}   // namespace cs
