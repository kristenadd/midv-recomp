#include "waitroom.h"

#include "room.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>

#include "sock.h"

namespace {
double now_seconds()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::string plain(const std::string &s)
{
	std::string o;
	for (char c : s) if (c >= 32 && c < 127 && c != '|' && c != ':' && o.size() < 24) o += c;
	return o.empty() ? std::string("Player") : o;
}
std::vector<std::string> split(const std::string &s, char c)
{
	std::vector<std::string> out;
	size_t a = 0;
	for (size_t i = 0; i <= s.size(); i++)
		if (i == s.size() || s[i] == c) { out.push_back(s.substr(a, i - a)); a = i + 1; }
	return out;
}
void prepare(SOCKET s)
{
	u_long nb = 1;
	ioctlsocket(s, FIONBIO, &nb);
	BOOL yes = TRUE;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&yes), sizeof yes);
}
bool send_line(SOCKET s, const std::string &line)
{
	// (a line is short and the socket's buffer empty: it goes at once or the connection is gone)
	const std::string l = line + "\n";
	return send(s, l.data(), int(l.size()), 0) == int(l.size());
}
// reads what has come; false when the other side is gone
bool read_into(SOCKET s, std::string &in)
{
	for (;;)
	{
		char buf[512];
		const int r = recv(s, buf, sizeof buf, 0);
		if (r > 0) { in.append(buf, size_t(r)); if (in.size() > 8192) return false; continue; }
		return r != 0 && WSAGetLastError() == WSAEWOULDBLOCK;
	}
}
bool take_line(std::string &in, std::string &line)
{
	const size_t n = in.find('\n');
	if (n == std::string::npos) return false;
	line = in.substr(0, n);
	in.erase(0, n + 1);
	return true;
}
}

WaitRoom::~WaitRoom() { close(); }

bool WaitRoom::open(int port, const std::string &game, const std::string &name, int most, bool upnp, std::string &error)
{
	close();
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { error = "no network"; return false; }
	m_wsa = true;
	const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	BOOL yes = TRUE;
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_ANY);
	a.sin_port = htons(u_short(port));
	u_long nb = 1;
	if (s == INVALID_SOCKET || setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof yes) != 0 ||
	    bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || listen(s, 4) != 0 || ioctlsocket(s, FIONBIO, &nb) != 0)
	{
		const int code = WSAGetLastError();
		error = "port " + std::to_string(port) + " cannot be opened (in use?)";
		room::log("waiting room: NOT opened - TCP port %d cannot be listened on: %s", port, room::wsa_text(code).c_str());
		if (s != INVALID_SOCKET) closesocket(s);
		WSACleanup(); m_wsa = false;
		return false;
	}
	m_listen = uintptr_t(s);
	const SOCKET u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);   // (the question that looks for rooms on the local network)
	if (u != INVALID_SOCKET)
	{
		setsockopt(u, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof yes);
		if (bind(u, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 && ioctlsocket(u, FIONBIO, &nb) == 0) m_udp = uintptr_t(u); else closesocket(u);
	}
	m_mode = 1;
	m_port = port; m_game = game; m_name = plain(name); m_most = std::clamp(most, 2, 4);
	m_cabinet = 1;
	m_started = false;
	m_note.clear();
	m_code.clear();
	m_router_done = false;
	m_router_open = false;
	{
		std::string all;
		for (const std::string &ip : room::local_ips()) all += (all.empty() ? "" : ", ") + ip;
		room::log("waiting room: opened for %s (up to %d cabinets) on TCP port %d, host \"%s\"; this PC's addresses: %s; found on the local network: %s",
		          game.c_str(), m_most, port, m_name.c_str(), all.empty() ? "none" : all.c_str(), m_udp != ~uintptr_t(0) ? "yes" : "no (UDP port not free)");
	}
	if (upnp)
		m_router = std::thread([this, port]() {
			std::string ext, err;
			m_router_open = room::upnp_open(port, ext, err);
			m_router_code = m_router_open ? room::invite_encode(ext, port) : std::string();
			m_router_note = m_router_open ? std::string() : "Players elsewhere cannot join: " + err + ".";
			m_router_done = true;
		});
	roster();
	return true;
}

bool WaitRoom::join(const std::string &address, int port, const std::string &name, std::string &error)
{
	close();
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { error = "no network"; return false; }
	m_wsa = true;
	addrinfo hints{}, *res = nullptr;
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	bool ok = false;
	int code = -1;   // (-1: the address itself is not known)
	room::log("waiting room: joining %s:%d as \"%s\" (this PC: %s)", address.c_str(), port, plain(name).c_str(), room::local_ip().c_str());
	if (getaddrinfo(address.c_str(), std::to_string(port).c_str(), &hints, &res) == 0 && res)
	{
		const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (s != INVALID_SOCKET)
		{
			prepare(s);
			connect(s, res->ai_addr, int(res->ai_addrlen));
			if (sock_connect_wait(s, 3000000, code)) { m_sock = uintptr_t(s); ok = true; }
			if (!ok) closesocket(s);
		}
		freeaddrinfo(res);
	}
	if (!ok)
	{
		const std::string at = address + ":" + std::to_string(port);
		error = code == -1 ? "the address " + address + " is not known"
		      : code == WSAECONNREFUSED ? "the PC at " + at + " answers, but no room is open there (the host has to open the room first)"
		      : code == WSAETIMEDOUT ? "no answer from " + at + " (the room is not open, or the host's router or firewall does not let the port through)"
		      : "no room answers at " + at + " (error " + std::to_string(code) + ")";
		room::log("waiting room: NOT joined - %s", code == -1 ? "the address is not known (name not resolved)" : room::wsa_text(code).c_str());
		WSACleanup(); m_wsa = false;
		return false;
	}
	m_mode = 2;
	m_address = address; m_port = port; m_name = plain(name);
	m_cabinet = 0;
	m_started = false;
	m_members.clear();
	m_in.clear();
	m_note = "Connected. Waiting for the host's list...";
	room::log("waiting room: connected to %s:%d, waiting for the host's list", address.c_str(), port);
	send_line(SOCKET(m_sock), "HELLO|" + m_name);
	return true;
}

void WaitRoom::close(bool keep_port)
{
	if (m_mode) room::log("waiting room: %s%s", m_mode == 1 ? "closed by this host" : "left", m_started ? " (the game starts)" : "");
	if (m_router.joinable()) m_router.join();
	if (m_mode == 1 && m_router_open && !keep_port) room::upnp_close(m_port);
	m_router_open = false;
	for (Guest &g : m_guests) closesocket(SOCKET(g.sock));
	m_guests.clear();
	for (uintptr_t *s : {&m_listen, &m_udp, &m_sock})
	{
		if (*s != ~uintptr_t(0)) closesocket(SOCKET(*s));
		*s = ~uintptr_t(0);
	}
	if (m_wsa) { WSACleanup(); m_wsa = false; }
	m_mode = 0;
	m_members.clear();
	m_in.clear();
}

void WaitRoom::roster()
{
	m_members.clear();
	m_members.push_back({1, m_name});
	for (const Guest &g : m_guests) m_members.push_back({g.cabinet, g.name});
	std::sort(m_members.begin(), m_members.end(), [](const Member &a, const Member &b) { return a.cabinet < b.cabinet; });
	m_changed = true;
}

void WaitRoom::tell_all()
{
	std::string list;
	for (const Member &m : m_members) list += "|" + std::to_string(m.cabinet) + ":" + m.name;
	for (size_t i = 0; i < m_guests.size();)
	{
		if (send_line(SOCKET(m_guests[i].sock), "ROSTER|" + m_game + "|" + std::to_string(m_guests[i].cabinet) + list)) { i++; continue; }
		room::log("waiting room: cabinet %d (\"%s\") is gone - the list could not be sent: %s", m_guests[i].cabinet, m_guests[i].name.c_str(), room::wsa_text(WSAGetLastError()).c_str());
		closesocket(SOCKET(m_guests[i].sock));
		m_guests.erase(m_guests.begin() + ptrdiff_t(i));
		roster();
		list.clear();
		for (const Member &m : m_members) list += "|" + std::to_string(m.cabinet) + ":" + m.name;
	}
	m_told = now_seconds();
	m_changed = false;
}

void WaitRoom::poll()
{
	if (m_mode == 1)
	{
		if (m_router_done && m_router.joinable())
		{
			m_router.join(); m_note = m_router_note; m_code = m_router_code;
			if (!m_code.empty()) room::log("waiting room: invite code %s", m_code.c_str());
		}
		// rooms looked for on the local network
		for (int k = 0; k < 8 && m_udp != ~uintptr_t(0); k++)
		{
			char q[64];
			sockaddr_in from{};
			socklen_t flen = sizeof from;
			const int n = recvfrom(SOCKET(m_udp), q, sizeof q, 0, reinterpret_cast<sockaddr *>(&from), &flen);
			if (n <= 0) break;
			if (size_t(n) == std::strlen(room::kLanQuestion) && std::memcmp(q, room::kLanQuestion, size_t(n)) == 0)
			{
				const std::string a = room::lan_answer(m_game, m_port, m_most, int(m_members.size()), m_name);
				sendto(SOCKET(m_udp), a.data(), int(a.size()), 0, reinterpret_cast<sockaddr *>(&from), flen);
			}
		}
		for (;;)
		{
			sockaddr_in from{};
			socklen_t flen = sizeof from;
			const SOCKET s = accept(SOCKET(m_listen), reinterpret_cast<sockaddr *>(&from), &flen);
			if (s == INVALID_SOCKET) break;
			prepare(s);
			char who[64] = "?";
			inet_ntop(AF_INET, &from.sin_addr, who, sizeof who);
			int cabinet = 0;
			for (int c = 2; c <= m_most && !cabinet; c++)
			{
				bool taken = false;
				for (const Guest &g : m_guests) taken |= g.cabinet == c;
				if (!taken) cabinet = c;
			}
			if (!cabinet) { room::log("waiting room: %s turned away - the room is full", who); send_line(s, "FULL"); closesocket(s); continue; }
			room::log("waiting room: %s has connected, cabinet %d", who, cabinet);
			m_guests.push_back({uintptr_t(s), "", "Player", cabinet});
			roster();
		}
		for (size_t i = 0; i < m_guests.size();)
		{
			Guest &g = m_guests[i];
			const bool there = read_into(SOCKET(g.sock), g.in);
			std::string line;
			while (take_line(g.in, line))
			{
				const std::vector<std::string> f = split(line, '|');
				if (f.size() >= 2 && f[0] == "HELLO") { g.name = plain(f[1]); roster(); room::log("waiting room: cabinet %d is \"%s\"", g.cabinet, g.name.c_str()); }
			}
			if (there) { i++; continue; }
			room::log("waiting room: cabinet %d (\"%s\") has left or was cut off", g.cabinet, g.name.c_str());
			closesocket(SOCKET(g.sock));
			m_guests.erase(m_guests.begin() + ptrdiff_t(i));
			roster();
		}
		if (m_changed || now_seconds() - m_told > 2.0) tell_all();
	}
	else if (m_mode == 2)
	{
		const bool there = read_into(SOCKET(m_sock), m_in);
		std::string line;
		while (take_line(m_in, line))
		{
			const std::vector<std::string> f = split(line, '|');
			if (f.size() >= 3 && f[0] == "ROSTER")
			{
				const size_t before = m_members.size();
				const int cab_before = m_cabinet;
				m_game = f[1];
				m_cabinet = std::atoi(f[2].c_str());
				m_members.clear();
				for (size_t k = 3; k < f.size(); k++)
				{
					const size_t c = f[k].find(':');
					if (c != std::string::npos) m_members.push_back({std::atoi(f[k].c_str()), f[k].substr(c + 1)});
				}
				m_note = "In the room. The host starts the game.";
				if (m_members.size() != before || m_cabinet != cab_before) room::log("waiting room: in the room for %s as cabinet %d, %d in it", m_game.c_str(), m_cabinet, int(m_members.size()));
			}
			else if (f.size() >= 2 && f[0] == "START") { m_game = f[1]; m_started = true; room::log("waiting room: the host starts %s - this launcher starts it as cabinet %d, joining %s:%d", m_game.c_str(), m_cabinet, m_address.c_str(), m_port); }
			else if (!f.empty() && f[0] == "FULL") { room::log("waiting room: turned away - the room is full"); m_note = "The room is full."; close(); return; }
		}
		if (!there && !m_started)
		{
			room::log("waiting room: the connection to the host has ended (the host closed the room, or it was cut off)");
			close();
			m_note = "The host has closed the room.";
		}
	}
}

void WaitRoom::start()
{
	if (m_mode != 1) return;
	for (Guest &g : m_guests) send_line(SOCKET(g.sock), "START|" + m_game);
	m_started = true;
	room::log("waiting room: this host starts %s for %d cabinets", m_game.c_str(), int(m_members.size()));
}
