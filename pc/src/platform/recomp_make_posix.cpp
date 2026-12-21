// recomp_make where the program is not built for Windows (macOS, Linux; Android's modules are made on the machine that
// builds the app): the same three steps as recomp_make.cpp - the headless machine writes the game's program as C++, the
// files are compiled side by side, linked into one shared library - with the system's C++ compiler (RecompTools::compiler,
// target_flags) in place of Zig. Nothing is translated anywhere: the module is the static program.
#include "recomp_make.h"

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char **environ;

namespace {

std::string read_file(const std::string &p)
{
	std::string s;
	if (FILE *f = std::fopen(p.c_str(), "rb"))
	{
		char buf[4096]; size_t n;
		while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
		std::fclose(f);
	}
	return s;
}

void remove_tree(const std::string &dir)
{
	if (DIR *d = opendir(dir.c_str()))
	{
		while (dirent *e = readdir(d))
		{
			const std::string n = e->d_name;
			if (n == "." || n == "..") continue;
			const std::string p = dir + "/" + n;
			struct stat st{};
			if (lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) remove_tree(p);
			else unlink(p.c_str());
		}
		closedir(d);
	}
	rmdir(dir.c_str());
}

std::vector<std::string> files_of(const std::string &dir, const std::string &prefix, const std::string &suffix)
{
	std::vector<std::string> out;
	if (DIR *d = opendir(dir.c_str()))
	{
		while (dirent *e = readdir(d))
		{
			const std::string n = e->d_name;
			if (n.size() >= prefix.size() + suffix.size() && n.compare(0, prefix.size(), prefix) == 0 && n.compare(n.size() - suffix.size(), suffix.size(), suffix) == 0)
				out.push_back(dir + "/" + n);
		}
		closedir(d);
	}
	std::sort(out.begin(), out.end());
	return out;
}

// the processes started here, ended together when the attempt is given up
std::vector<pid_t> &children() { static std::vector<pid_t> c; return c; }
void end_all()
{
	for (pid_t p : children()) kill(-p, SIGTERM);   // (each is the leader of its own group: what it started ends too)
	children().clear();
}

// starts `argv` in `cwd` with `extra` added to the environment, its output into `log_path`; -1 when it cannot be started
pid_t start(const std::vector<std::string> &argv, const std::string &cwd, const std::vector<std::string> &extra, const std::string &log_path)
{
	std::vector<std::string> env;
	for (char **e = environ; *e; e++)
	{
		const std::string v = *e;
		bool replaced = false;
		for (const std::string &x : extra) replaced |= v.compare(0, x.find('=') + 1, x, 0, x.find('=') + 1) == 0;
		if (!replaced) env.push_back(v);
	}
	env.insert(env.end(), extra.begin(), extra.end());
	std::vector<char *> a, e;
	for (const std::string &s : argv) a.push_back(const_cast<char *>(s.c_str()));
	a.push_back(nullptr);
	for (const std::string &s : env) e.push_back(const_cast<char *>(s.c_str()));
	e.push_back(nullptr);
	const pid_t pid = fork();
	if (pid < 0) return -1;
	if (pid == 0)
	{
		setpgid(0, 0);
		if (chdir(cwd.c_str()) != 0) _exit(127);
		const int fd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); close(fd); }
		(void)nice(5);
		// (execvpe is not on macOS: the environment is set, then the PATH is searched)
		environ = e.data();
		execvp(a[0], a.data());
		_exit(127);
	}
	setpgid(pid, pid);
	children().push_back(pid);
	return pid;
}

// waits for one process: its exit code (-1 when it did not end normally)
int reap(pid_t pid, bool block)
{
	int status = 0;
	const pid_t r = waitpid(pid, &status, block ? 0 : WNOHANG);
	if (r == 0) return -2;   // (still running)
	children().erase(std::remove(children().begin(), children().end(), pid), children().end());
	if (r < 0) return -1;
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool wait_for(pid_t pid, const RecompBuildStep &ui)
{
	for (;;)
	{
		const int code = reap(pid, false);
		if (code != -2) return code == 0;
		if (ui.idle && !ui.idle()) { end_all(); return false; }
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
}

std::vector<std::string> words(const std::string &s)
{
	std::vector<std::string> w;
	size_t i = 0;
	while (i < s.size())
	{
		while (i < s.size() && s[i] == ' ') i++;
		const size_t j = s.find(' ', i);
		if (i < s.size()) w.push_back(s.substr(i, j == std::string::npos ? std::string::npos : j - i));
		i = j == std::string::npos ? s.size() : j;
	}
	return w;
}

}

RecompMade recomp_make(const RecompTools &tools, const std::string &rom_zip, const std::string &version, int steady,
                       const std::string &dll, const std::string &work, const std::string &cache, const RecompBuildStep &ui, std::string &log)
{
	(void)cache;
	remove_tree(work);
	mkdir(work.c_str(), 0755);
	auto given_up = [&]() {
		if (!ui.idle || ui.idle()) return false;
		end_all();
		remove_tree(work);
		log = "given up";
		return true;
	};
	auto fail = [&](const std::string &why) { end_all(); log = why + " (see " + work + ")"; return RecompMade::Failed; };
	const size_t cores = std::max(1u, std::thread::hardware_concurrency());

	// 1. the machine from the ROMs; the code found in memory and written as C++ (recomp_make.cpp says why so)
	if (ui.say) ui.say("Recompiling the game from your ROMs\nreading the program");
	{
		const char *play_env = std::getenv("CRUISN_RECOMP_PLAY");
		const bool play = play_env && play_env[0] == '1';
		std::vector<std::string> extra = {"DEFAULT_NV=1", "NORASTER=1", "STEADY=" + std::to_string(steady),
		                                  "RECOMP_OUT=" + work + "/p", "RECOMP_NAME=" + version,
		                                  "RECOMP_PARTS=" + std::to_string(std::clamp<size_t>(cores, 8, 24)), "RECOMP_DCS_PARTS=2"};
		if (play) extra.push_back("AUTOPILOT=1");
		const bool seattle = version.rfind("calspeed", 0) == 0;
		std::vector<std::string> argv = {tools.generator, "--rom", rom_zip, "--ver", version};
		for (const std::string &w : words(seattle ? "--frames 8800 --service-tour 3000" : play ? "--frames 4000 --autoplay" : "--frames 1200")) argv.push_back(w);
		const pid_t h = start(argv, work, extra, work + "/recompile.log");
		if (h < 0) return fail("the recompiler could not be started");
		if (!wait_for(h, ui)) return given_up() ? RecompMade::GivenUp : fail("the recompiler failed");
	}

	// 2. compiled side by side
	std::vector<std::string> files = files_of(work, "p_", ".cpp");
	if (files.empty()) return fail("the recompiler wrote nothing");
	files.push_back(tools.src + "/compat/cruisn_rc_module.cpp");
	std::vector<std::string> flags = {"-c", "-O2", "-std=c++20", "-ffp-contract=off", "-fPIC", "-fvisibility=hidden",
	                                  "-Wno-invalid-offsetof", "-I", tools.src};
	for (const std::string &w : words(tools.target_flags)) flags.push_back(w);
	const size_t lanes = cores > 2 ? cores - 1 : 1;
	std::vector<std::string> objects(files.size());
	size_t next = 0, done = 0;
	std::vector<std::pair<pid_t, size_t>> running;
	while (done < files.size())
	{
		while (next < files.size() && running.size() < lanes)
		{
			objects[next] = work + "/o_" + std::to_string(next) + ".o";
			std::vector<std::string> argv = words(tools.compiler);
			argv.insert(argv.end(), flags.begin(), flags.end());
			argv.insert(argv.end(), {"-o", objects[next], files[next]});
			const pid_t h = start(argv, work, {}, work + "/cc_" + std::to_string(next) + ".log");
			if (h < 0) return fail("the compiler could not be started");
			running.push_back({h, next});
			next++;
		}
		if (ui.say)
		{
			char t[160];
			std::snprintf(t, sizeof(t), "Recompiling the game from your ROMs\ncompiling, %zu of %zu", done, files.size());
			ui.say(t);
		}
		bool any = false;
		for (size_t i = 0; i < running.size(); i++)
		{
			const int code = reap(running[i].first, false);
			if (code == -2) continue;
			const size_t which = running[i].second;
			running.erase(running.begin() + long(i));
			if (code != 0) return fail("compiling " + files[which] + " failed: " + read_file(work + "/cc_" + std::to_string(which) + ".log").substr(0, 400));
			done++;
			any = true;
			break;
		}
		if (!any)
		{
			if (given_up()) return RecompMade::GivenUp;
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
	}

	// 3. linked into a shared library
	if (ui.say) ui.say("Recompiling the game from your ROMs\nlinking");
	{
		std::vector<std::string> argv = words(tools.compiler);
		argv.push_back("-shared");
		for (const std::string &w : words(tools.target_flags)) argv.push_back(w);
		argv.insert(argv.end(), {"-o", work + "/module.so"});
		argv.insert(argv.end(), objects.begin(), objects.end());
		const pid_t h = start(argv, work, {}, work + "/link.log");
		if (h < 0) return fail("the linker could not be started");
		if (!wait_for(h, ui)) return given_up() ? RecompMade::GivenUp : fail("linking failed: " + read_file(work + "/link.log").substr(0, 400));
	}
	if (std::rename((work + "/module.so").c_str(), dll.c_str()) != 0)
	{
		// (another file system: copied)
		const std::string data = read_file(work + "/module.so");
		FILE *f = std::fopen(dll.c_str(), "wb");
		if (!f || std::fwrite(data.data(), 1, data.size(), f) != data.size()) { if (f) std::fclose(f); return fail("the module could not be kept at " + dll); }
		std::fclose(f);
	}
	remove_tree(work);
	log = "made " + dll;
	return RecompMade::Yes;
}
