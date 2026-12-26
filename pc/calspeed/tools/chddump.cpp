// chddump <disk.chd> <raw image> : unpacks a hard disk image of MAME's, for tools/csfs.py (tools/make_source.sh builds and runs it)
#include "machine/chd_reader.h"
int main(int c, char **v)
{
	ChdReader r; std::string e;
	if (!r.open(v[1], e)) { std::printf("%s\n", e.c_str()); return 1; }
	uint32_t cy, h, s, b; if (r.geometry(cy, h, s, b)) std::printf("chs %u %u %u %u, %llu bytes\n", cy, h, s, b, (unsigned long long)r.logical_bytes());
	FILE *f = std::fopen(v[2], "wb"); std::vector<uint8_t> buf(r.hunk_bytes());
	uint64_t left = r.logical_bytes();
	for (uint32_t i = 0; i < r.hunk_count(); i++)
	{
		if (!r.read_hunk(i, buf.data(), &e)) { std::printf("hunk %u: %s\n", i, e.c_str()); return 1; }
		size_t n = size_t(std::min<uint64_t>(left, buf.size())); left -= n;
		bool zero = true; for (size_t k = 0; k < n; k++) if (buf[k]) { zero = false; break; }
		if (zero) std::fseek(f, long(n), SEEK_CUR); else std::fwrite(buf.data(), 1, n, f);
	}
	std::fclose(f); return 0;
}
