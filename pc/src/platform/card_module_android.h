// The recompiled program of a game (libmidv_<game>.so, 30-50 MB) from the memory card, where the cabinet has the room:
// its own storage is 1.6 GB, nearly full. The file is beside the ROM set, in the app's own folder on the card.
//
// Android runs no code from a card, so the file is copied to one in memory (memfd_create) and linked from there.
// That memory cannot be taken back while the game runs, as the pages of an APK can: about 35 MB less is free with Off
// Road Challenge, the largest; its speed is the same. An APK that holds the program (build.sh, CODE_IN_APK=1) works as before:
// it is used when the card has none.
#pragma once
#include <android/dlext.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <string>
#include <vector>

#include "machine/recomp_module.h"

// rom: the ROM set's path; lib: libmidv_<game>.so. note: what was done, for the log.
inline bool load_card_module(const std::string &rom, const std::string &lib, std::string &err, std::string &note)
{
	const std::string path = rom.substr(0, rom.find_last_of('/') + 1) + lib;
	const int in = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (in < 0)
	{
		note = "from the APK";
		if (recomp_load_module(lib, err)) return true;
		err += "; and none on the card: " + path + " (" + std::strerror(errno) + ")";
		return false;
	}
	struct stat st{};
	fstat(in, &st);
	const int fd = int(syscall(__NR_memfd_create, "midv_program", 1u /* MFD_CLOEXEC */));
	off_t done = 0;
	bool ok = fd >= 0;
	std::vector<char> buf(1 << 20);
	for (ssize_t n; ok && (n = read(in, buf.data(), buf.size())) > 0; done += n)
		for (ssize_t w = 0; ok && w < n; )
		{
			const ssize_t k = write(fd, buf.data() + w, size_t(n - w));
			if (k <= 0) ok = false; else w += k;
		}
	const int why = errno;
	posix_fadvise(in, 0, 0, POSIX_FADV_DONTNEED);   // (the card's copy need not stay in memory as well)
	close(in);
	if (!ok || done != st.st_size)
	{
		if (fd >= 0) close(fd);
		err = "cannot copy " + path + " to memory (" + std::strerror(why) + ")";
		return false;
	}
	android_dlextinfo ext{};
	ext.flags = ANDROID_DLEXT_USE_LIBRARY_FD;
	ext.library_fd = fd;
	void *h = android_dlopen_ext(lib.c_str(), RTLD_NOW | RTLD_LOCAL, &ext);
	close(fd);
	if (!h) { const char *e = dlerror(); err = "cannot load " + path + " (" + (e ? e : "?") + ")"; return false; }
	note = "from the card, " + std::to_string((long long)done) + " bytes";
	return recomp_use_module(h, path, err);
}
