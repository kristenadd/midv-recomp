// The game's files: from MAME's disk image (calspeed.chd) or from a folder they were unpacked to (tools/csfs.py).
#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

class ChdReader;

namespace cs {

using Bytes = std::vector<uint8_t>;

class Disk
{
public:
	Disk();
	~Disk();
	bool open(const std::string &path, std::string &err);          // a .chd file or a folder
	bool read(const std::string &name, Bytes &out) const;          // "sf/test.w1", capitals or not; false: no such file
	bool exists(const std::string &name) const;
	struct File { uint32_t size = 0; std::vector<std::pair<uint32_t, uint32_t>> parts; std::string path; };   // (parts: first sector, bytes)
	bool find(const std::string &name, File &f) const;
	uint32_t read_at(const File &f, uint32_t at, void *to, uint32_t n) const;   // the bytes read; from any thread
	std::vector<std::string> list(const std::string &folder, const std::string &end) const;   // names in the disk's order

private:
	bool layout(uint32_t header, File &f) const;
	bool sectors(uint32_t first, uint32_t count, uint8_t *dst) const;
	bool contents(uint32_t header, Bytes &out) const;
	void walk(uint32_t number, const std::string &path, int depth);
	mutable std::mutex m_lock;
	std::unique_ptr<ChdReader> m_chd;
	std::string m_folder;
	std::vector<uint32_t> m_table;                                 // file 0: the header sectors
	std::unordered_map<std::string, uint32_t> m_files;             // lower case name -> header sector
	std::vector<std::string> m_names;                              // all, in the disk's order
	std::unordered_map<std::string, std::string> m_paths;          // (a folder's: lower case name -> its path)
};

std::string lower(std::string s);
inline uint32_t rd32(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
inline int16_t rd16s(const uint8_t *p) { return int16_t(p[0] | p[1] << 8); }
inline float rdf(const uint8_t *p) { union { uint32_t u; float f; } v{rd32(p)}; return v.f; }

}   // namespace cs
