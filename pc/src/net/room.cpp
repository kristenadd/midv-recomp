#include "room.h"

#include <algorithm>
#include <cstdarg>
#include <mutex>
#include <chrono>
#include <cstdio>
#include <cstring>

#include "sock.h"
#include "platform/os.h"
#ifdef _WIN32
#include <winhttp.h>
#include <iphlpapi.h>
#else
#include <ifaddrs.h>
#include <net/if.h>
#endif

namespace room {

const char *const kLanQuestion = "MIDVFIND1";

namespace {
struct Wsa
{
	Wsa() { WSADATA d; WSAStartup(MAKEWORD(2, 2), &d); }
	~Wsa() { WSACleanup(); }
};
#ifdef _WIN32
std::wstring wide(const std::string &s)
{
	if (s.empty()) return L"";
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
	std::wstring w(size_t(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
	return w;
}
std::string narrow(const wchar_t *w)
{
	if (!w) return "";
	const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	std::string s(size_t(std::max(0, n - 1)), '\0');
	if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
	return s;
}
#else
std::wstring wide(const std::string &s) { return std::wstring(s.begin(), s.end()); }   // (only ASCII goes this way: URLs, headers)
std::string narrow(const wchar_t *w)
{
	std::string o;
	for (; w && *w; w++) o += char(*w);
	return o;
}
#endif
std::vector<std::string> split(const std::string &s, char c)
{
	std::vector<std::string> out;
	size_t a = 0;
	for (size_t i = 0; i <= s.size(); i++)
		if (i == s.size() || s[i] == c) { out.push_back(s.substr(a, i - a)); a = i + 1; }
	return out;
}
// a name as it may stand in a list: printable ASCII without the separators, 24 characters
std::string plain(const std::string &s)
{
	std::string o;
	for (char c : s) if (c >= 32 && c < 127 && c != '|' && c != '&' && c != '=' && c != '?' && c != '#' && c != '%' && o.size() < 24) o += c;
	return o;
}
std::string encode(const std::string &s)
{
	std::string o;
	for (char c : s) o += c == ' ' ? std::string("%20") : std::string(1, c);
	return o;
}
bool is_private(const std::string &ip)
{
	unsigned a = 0, b = 0;
	if (std::sscanf(ip.c_str(), "%u.%u", &a, &b) != 2) return true;
	return a == 10 || a == 127 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b < 32) || (a == 100 && b >= 64 && b < 128) || (a == 169 && b == 254);
}
}

std::string local_ip()
{
	// (the address the system would send from towards the internet: a UDP socket "connected" there sends nothing)
	Wsa wsa;
	std::string ip;
	const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == INVALID_SOCKET) return ip;
	sockaddr_in to{};
	to.sin_family = AF_INET;
	to.sin_port = htons(53);
	inet_pton(AF_INET, "192.0.2.1", &to.sin_addr);
	sockaddr_in me{};
	socklen_t len = sizeof me;
	if (connect(s, reinterpret_cast<sockaddr *>(&to), sizeof to) == 0 && getsockname(s, reinterpret_cast<sockaddr *>(&me), &len) == 0)
	{
		char buf[64] = {};
		if (inet_ntop(AF_INET, &me.sin_addr, buf, sizeof buf)) ip = buf;
	}
	closesocket(s);
	return ip == "0.0.0.0" ? std::string() : ip;
}

std::vector<std::string> local_ips()
{
	std::vector<std::string> ips;
	const std::string first = local_ip();
	if (!first.empty()) ips.push_back(first);
#ifndef _WIN32
	// (the system's interfaces: up, not the loopback, IPv4)
	ifaddrs *list = nullptr;
	if (getifaddrs(&list) != 0) return ips;
	for (const ifaddrs *a = list; a; a = a->ifa_next)
	{
		if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK)) continue;
		// (the bridges of virtual machines and containers: networks inside this machine)
		const std::string what = a->ifa_name ? a->ifa_name : "";
		bool inside = false;
		for (const char *k : {"bridge", "docker", "vmnet", "vboxnet", "utun", "veth"}) inside |= what.rfind(k, 0) == 0;
		if (inside) continue;
		char text[64] = {};
		if (!inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in *>(a->ifa_addr)->sin_addr, text, sizeof text)) continue;
		const std::string ip = text;
		if (ip.rfind("169.254.", 0) == 0 || ip == "0.0.0.0") continue;
		if (std::find(ips.begin(), ips.end(), ip) == ips.end()) ips.push_back(ip);
	}
	freeifaddrs(list);
	return ips;
#else
	ULONG size = 16384;
	std::vector<uint8_t> buf(size);
	if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()), &size) == ERROR_BUFFER_OVERFLOW)
	{
		buf.resize(size);
		if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()), &size) != NO_ERROR) return ips;
	}
	for (const IP_ADAPTER_ADDRESSES *a = reinterpret_cast<const IP_ADAPTER_ADDRESSES *>(buf.data()); a; a = a->Next)
	{
		if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
		// (the switches of virtual machines - Hyper-V, WSL, VirtualBox, VMware - are networks inside this PC: no other
		// player is there, and an invite code for one of them leads nowhere)
		const std::string what = narrow(a->Description) + " " + narrow(a->FriendlyName);
		bool inside = false;
		for (const char *k : {"Hyper-V", "vEthernet", "WSL", "VirtualBox", "VMware", "Loopback"}) inside |= what.find(k) != std::string::npos;
		if (inside) continue;
		for (const IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u; u = u->Next)
		{
			if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
			char text[64] = {};
			if (!inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in *>(u->Address.lpSockaddr)->sin_addr, text, sizeof text)) continue;
			const std::string ip = text;
			if (ip.rfind("169.254.", 0) == 0 || ip == "0.0.0.0") continue;   // (a card without a network)
			if (std::find(ips.begin(), ips.end(), ip) == ips.end()) ips.push_back(ip);
		}
	}
	return ips;
#endif
}

// ---- the router's port (UPnP). The router is asked directly: found by the search on the PC's own network card
// (SSDP), its description read, and the port mapping asked of its WAN connection service (SOAP). Windows has a
// service for this (IUPnPNAT); on the PC this was written on it did not find a router that answers the search.

namespace {
// a web request: plain text back; `send` and `headers` for the router's SOAP calls
#ifdef _WIN32
bool http(const wchar_t *verb, const std::string &url, std::string &body, std::string &error, const std::string &send = std::string(), const std::wstring &headers = std::wstring())
{
	body.clear();
	const std::wstring wurl = wide(url);
	URL_COMPONENTS u{};
	u.dwStructSize = sizeof u;
	wchar_t host[256] = {}, path[1024] = {};
	u.lpszHostName = host; u.dwHostNameLength = 255;
	u.lpszUrlPath = path; u.dwUrlPathLength = 1023;
	if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &u)) { error = "not a web address"; return false; }
	bool ok = false;
	HINTERNET ses = WinHttpOpen(L"MidVRecomp", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	HINTERNET con = ses ? WinHttpConnect(ses, host, u.nPort, 0) : nullptr;
	HINTERNET req = con ? WinHttpOpenRequest(con, verb, path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
	if (req)
	{
		WinHttpSetTimeouts(req, 4000, 4000, 4000, 4000);
		if (WinHttpSendRequest(req, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), headers.empty() ? 0 : DWORD(-1), send.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char *>(send.data()), DWORD(send.size()), DWORD(send.size()), 0) && WinHttpReceiveResponse(req, nullptr))
		{
			DWORD status = 0, len = sizeof status;
			WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
			for (;;)
			{
				char buf[2048];
				DWORD got = 0;
				if (!WinHttpReadData(req, buf, sizeof buf, &got) || got == 0) break;
				body.append(buf, got);
				if (body.size() > 65536) break;
			}
			ok = status == 200;
			if (!ok) error = "the answer was " + std::to_string(status);
		}
		else error = "no answer";
	}
	else error = "no answer";
	if (req) WinHttpCloseHandle(req);
	if (con) WinHttpCloseHandle(con);
	if (ses) WinHttpCloseHandle(ses);
	return ok;
}

#else
bool http(const wchar_t *verb, const std::string &url, std::string &body, std::string &error, const std::string &send = std::string(), const std::wstring &headers = std::wstring())
{
	// plain HTTP/1.0 over a socket: the router's UPnP (always http) and a lobby at an http address. (An https lobby
	// needs a TLS library this build does not have yet.)
	body.clear();
	if (url.rfind("https://", 0) == 0) { error = "https is not supported in this build"; return false; }
	if (url.rfind("http://", 0) != 0) { error = "not a web address"; return false; }
	std::string rest = url.substr(7), hostport, path = "/";
	const size_t slash = rest.find('/');
	hostport = slash == std::string::npos ? rest : rest.substr(0, slash);
	if (slash != std::string::npos) path = rest.substr(slash);
	std::string host = hostport, port = "80";
	if (const size_t colon = hostport.rfind(':'); colon != std::string::npos) { host = hostport.substr(0, colon); port = hostport.substr(colon + 1); }
	if (host.empty()) { error = "not a web address"; return false; }
	Wsa wsa;
	addrinfo hints{}, *res = nullptr;
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) { error = "no answer"; return false; }
	const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	bool ok = false;
	if (s != INVALID_SOCKET)
	{
		timeval tv{};
		tv.tv_sec = 4;
		setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&tv), sizeof tv);
		setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&tv), sizeof tv);
		if (connect(s, res->ai_addr, socklen_t(res->ai_addrlen)) == 0)
		{
			std::string req = narrow(verb) + " " + path + " HTTP/1.0\r\nHost: " + hostport + "\r\nUser-Agent: MidVRecomp\r\nConnection: close\r\n";
			req += narrow(headers.c_str());
			if (!send.empty() || narrow(verb) == "POST") req += "Content-Length: " + std::to_string(send.size()) + "\r\n";
			req += "\r\n" + send;
			size_t at = 0;
			while (at < req.size()) { const auto n = ::send(s, req.data() + at, int(req.size() - at), 0); if (n <= 0) break; at += size_t(n); }
			std::string all;
			for (;;)
			{
				char buf[2048];
				const auto n = recv(s, buf, sizeof buf, 0);
				if (n <= 0) break;
				all.append(buf, size_t(n));
				if (all.size() > 65536 + 4096) break;
			}
			int status = 0;
			std::sscanf(all.c_str(), "HTTP/%*d.%*d %d", &status);
			const size_t head_end = all.find("\r\n\r\n");
			if (head_end != std::string::npos) body = all.substr(head_end + 4, 65536);
			ok = status == 200;
			if (!ok) error = status ? "the answer was " + std::to_string(status) : "no answer";
		}
		else error = "no answer";
		closesocket(s);
	}
	else error = "no answer";
	freeaddrinfo(res);
	return ok;
}

#endif
struct Gateway { std::string control, service; };   // where the port mapping is asked, and of which service

std::string between(const std::string &s, const std::string &a, const std::string &b, size_t from = 0)
{
	const size_t i = s.find(a, from);
	if (i == std::string::npos) return "";
	const size_t j = s.find(b, i + a.size());
	return j == std::string::npos ? "" : s.substr(i + a.size(), j - i - a.size());
}

bool find_gateway(Gateway &g, std::string &error)
{
	const std::string me = local_ip();
	if (me.empty()) { error = "this PC has no network address"; return false; }
	Wsa wsa;
	const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == INVALID_SOCKET) { error = "no socket"; return false; }
	sockaddr_in self{};
	self.sin_family = AF_INET;
	inet_pton(AF_INET, me.c_str(), &self.sin_addr);
	bind(s, reinterpret_cast<sockaddr *>(&self), sizeof self);
	setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char *>(&self.sin_addr), sizeof self.sin_addr);
	u_long nb = 1;
	ioctlsocket(s, FIONBIO, &nb);
	sockaddr_in to{};
	to.sin_family = AF_INET;
	to.sin_port = htons(1900);
	inet_pton(AF_INET, "239.255.255.250", &to.sin_addr);
	std::string location;
	const auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [&]() { return int(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()); };
	int asked = -1000;
	while (location.empty() && elapsed() < 3500)
	{
		if (elapsed() - asked >= 800)
		{
			for (const char *st : {"urn:schemas-upnp-org:device:InternetGatewayDevice:1", "urn:schemas-upnp-org:device:InternetGatewayDevice:2"})
			{
				const std::string q = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") + st + "\r\n\r\n";
				sendto(s, q.data(), int(q.size()), 0, reinterpret_cast<sockaddr *>(&to), sizeof to);
			}
			asked = elapsed();
		}
		char buf[2048];
		const int n = recv(s, buf, sizeof buf - 1, 0);
		if (n <= 0) { Sleep(20); continue; }
		buf[n] = 0;
		std::string low(buf);
		for (char &c : low) c = char(c >= 'A' && c <= 'Z' ? c + 32 : c);
		const size_t at = low.find("location:");
		if (at == std::string::npos || low.find("internetgatewaydevice") == std::string::npos) continue;
		std::string url(buf + at + 9);
		url = url.substr(0, url.find('\r'));
		while (!url.empty() && url[0] == ' ') url.erase(0, 1);
		location = url;
	}
	closesocket(s);
	if (location.empty()) { error = "no router answered (UPnP is off in it, or there is none)"; return false; }
	std::string xml, e;
	if (!http(L"GET", location, xml, e)) { error = "the router's description cannot be read (" + e + ")"; return false; }
	for (const char *svc : {"urn:schemas-upnp-org:service:WANIPConnection:2", "urn:schemas-upnp-org:service:WANIPConnection:1", "urn:schemas-upnp-org:service:WANPPPConnection:1"})
	{
		const size_t at = xml.find(svc);
		if (at == std::string::npos) continue;
		std::string ctl = between(xml, "<controlURL>", "</controlURL>", at);
		if (ctl.empty()) continue;
		// (the control address is given from the description's own place)
		if (ctl.rfind("http", 0) != 0)
		{
			const size_t host_end = location.find('/', location.find("://") + 3);
			const std::string root = host_end == std::string::npos ? location : location.substr(0, host_end);
			ctl = root + (ctl[0] == '/' ? "" : "/") + ctl;
		}
		g.control = ctl;
		g.service = svc;
		return true;
	}
	error = "the router offers no port mapping";
	return false;
}

bool soap(const Gateway &g, const std::string &action, const std::string &args, std::string &answer, std::string &error)
{
	const std::string body = "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
	                         "<s:Body><u:" + action + " xmlns:u=\"" + g.service + "\">" + args + "</u:" + action + "></s:Body></s:Envelope>\r\n";
	const std::wstring headers = L"Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + wide(g.service) + L"#" + wide(action) + L"\"\r\n";
	return http(L"POST", g.control, answer, error, body, headers);
}
}

namespace { bool upnp_open_do(int port, std::string &external, std::string &error); }
bool upnp_open(int port, std::string &external, std::string &error)
{
	log("router (UPnP): asked to pass TCP port %d on to this PC (%s)", port, local_ip().c_str());
	const bool ok = upnp_open_do(port, external, error);
	if (ok) log("router (UPnP): port %d is open, public address %s", port, external.empty() ? "not told" : external.c_str());
	else log("router (UPnP): port %d NOT opened: %s", port, error.c_str());
	return ok;
}
namespace {
bool upnp_open_do(int port, std::string &external, std::string &error)
{
	external.clear();
	Gateway g;
	if (!find_gateway(g, error)) return false;
	const std::string me = local_ip(), p = std::to_string(port);
	std::string answer, e;
	const std::string map = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + p + "</NewExternalPort><NewProtocol>TCP</NewProtocol><NewInternalPort>" + p +
	                        "</NewInternalPort><NewInternalClient>" + me + "</NewInternalClient><NewEnabled>1</NewEnabled>"
	                        "<NewPortMappingDescription>MidV Recomp linked play</NewPortMappingDescription><NewLeaseDuration>0</NewLeaseDuration>";
	if (!soap(g, "AddPortMapping", map, answer, e))
	{
		const std::string code = between(answer, "<errorCode>", "</errorCode>"), why = between(answer, "<errorDescription>", "</errorDescription>");
		error = "the router refused to open port " + p + (code.empty() ? " (" + e + ")" : " (" + code + (why.empty() ? "" : " " + why) + ")");
		return false;
	}
	if (soap(g, "GetExternalIPAddress", "", answer, e)) external = between(answer, "<NewExternalIPAddress>", "</NewExternalIPAddress>");
	if (!external.empty() && is_private(external))
	{
		// (the router itself is behind another one: the port is open on it, and nobody outside reaches it)
		error = "the router has no public address of its own (" + external + "): the internet connection is shared (DS-Lite / carrier NAT), a room here cannot be reached from outside";
		soap(g, "DeletePortMapping", "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + p + "</NewExternalPort><NewProtocol>TCP</NewProtocol>", answer, e);
		return false;
	}
	return true;
}

}

void upnp_close(int port)
{
	log("router (UPnP): port %d is closed again", port);
	Gateway g;
	std::string answer, e;
	if (find_gateway(g, e))
		soap(g, "DeletePortMapping", "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) + "</NewExternalPort><NewProtocol>TCP</NewProtocol>", answer, e);
}

// ---- the invite code: four bytes of address, two of port, one of check = 56 bits = 12 characters of 32 (no I, L, O, U)

namespace { const char kAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"; }

std::string invite_encode(const std::string &ip, int port)
{
	unsigned a = 0, b = 0, c = 0, d = 0;
	if (std::sscanf(ip.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255 || port < 1 || port > 65535) return "";
	const uint8_t raw[6] = {uint8_t(a), uint8_t(b), uint8_t(c), uint8_t(d), uint8_t(port >> 8), uint8_t(port)};
	uint8_t sum = 0x5a;
	for (uint8_t x : raw) sum = uint8_t(sum * 31 + x);
	uint64_t v = 0;
	for (uint8_t x : raw) v = v << 8 | x;
	v = v << 8 | sum;
	std::string out;
	for (int i = 11; i >= 0; i--)
	{
		out += kAlphabet[(v >> (i * 5)) & 31];
		if (i == 8 || i == 4) out += '-';
	}
	return out;   // (60 bits printed for 56: the first character is 0 or 1)
}

bool invite_decode(const std::string &text, std::string &address, int &port)
{
	std::string t;
	for (char c : text) if (c != ' ' && c != '\t' && c != '\r' && c != '\n') t += c;
	if (t.empty()) return false;
	// a code: twelve characters of the alphabet, with or without the dashes
	std::string code;
	bool only_code = true;
	for (char c : t)
	{
		if (c == '-') continue;
		char u = char(c >= 'a' && c <= 'z' ? c - 32 : c);
		if (u == 'O') u = '0';
		if (u == 'I' || u == 'L') u = '1';
		if (!std::strchr(kAlphabet, u)) { only_code = false; break; }
		code += u;
	}
	if (only_code && code.size() == 12)
	{
		uint64_t v = 0;
		for (char c : code) v = v << 5 | uint64_t(std::strchr(kAlphabet, c) - kAlphabet);
		const uint8_t sum = uint8_t(v);
		uint8_t raw[6];
		for (int i = 0; i < 6; i++) raw[i] = uint8_t(v >> (8 * (6 - i)));
		uint8_t check = 0x5a;
		for (uint8_t x : raw) check = uint8_t(check * 31 + x);
		if (check != sum || (v >> 56) != 0) return false;
		char buf[32];
		std::snprintf(buf, sizeof buf, "%u.%u.%u.%u", raw[0], raw[1], raw[2], raw[3]);
		address = buf;
		port = raw[4] << 8 | raw[5];
		return port != 0;
	}
	// an address, with or without ":port"
	const size_t colon = t.rfind(':');
	if (colon != std::string::npos && t.find(':') == colon)
	{
		const int p = std::atoi(t.c_str() + colon + 1);
		if (p < 1 || p > 65535) return false;
		address = t.substr(0, colon);
		port = p;
		return !address.empty();
	}
	address = t;
	return true;
}

// ---- rooms on the local network

std::string lan_answer(const std::string &game, int port, int cabinets, int players, const std::string &name)
{
	return "MIDVROOM1|" + plain(game) + "|" + std::to_string(port) + "|" + std::to_string(cabinets) + "|" + std::to_string(players) + "|" + plain(name);
}

std::vector<Found> lan_find(int port, int ms)
{
	// The question goes out on every network this PC is in - one socket per address, each bound to its own, so that
	// the broadcast leaves by that network's card (a broadcast from an unbound socket takes the first card only: a
	// room on a virtual network beside the PC's own - ZeroTier - was then never asked) - and to this PC itself.
	Wsa wsa;
	std::vector<Found> found;
	std::vector<SOCKET> socks;
	std::vector<std::string> mine = local_ips();
	mine.push_back("127.0.0.1");
	for (const std::string &ip : mine)
	{
		const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		if (s == INVALID_SOCKET) continue;
		BOOL yes = TRUE;
		setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char *>(&yes), sizeof yes);
		sockaddr_in self{};
		self.sin_family = AF_INET;
		inet_pton(AF_INET, ip.c_str(), &self.sin_addr);
		u_long nb = 1;
		if (bind(s, reinterpret_cast<sockaddr *>(&self), sizeof self) != 0 || ioctlsocket(s, FIONBIO, &nb) != 0) { closesocket(s); continue; }
		socks.push_back(s);
	}
	const auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [&]() { return int(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()); };
	int asked = -1000;
	while (elapsed() < ms && !socks.empty())
	{
		if (elapsed() - asked >= 250)   // (asked several times: a broadcast may be lost)
		{
			for (size_t k = 0; k < socks.size(); k++)
			{
				sockaddr_in to{};
				to.sin_family = AF_INET;
				to.sin_port = htons(u_short(port));
				if (k + 1 == socks.size()) inet_pton(AF_INET, "127.0.0.1", &to.sin_addr); else to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
				sendto(socks[k], kLanQuestion, int(std::strlen(kLanQuestion)), 0, reinterpret_cast<sockaddr *>(&to), sizeof to);
			}
			asked = elapsed();
		}
		bool any = false;
		for (const SOCKET s : socks)
		{
			char buf[256];
			sockaddr_in from{};
			socklen_t flen = sizeof from;
			const int n = recvfrom(s, buf, sizeof buf - 1, 0, reinterpret_cast<sockaddr *>(&from), &flen);
			if (n <= 0) continue;
			any = true;
			buf[n] = 0;
			const std::vector<std::string> f = split(buf, '|');
			if (f.size() < 6 || f[0] != "MIDVROOM1") continue;
			Found r;
			char ip[64] = {};
			inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
			r.address = ip;
			r.game = plain(f[1]);
			r.port = std::atoi(f[2].c_str());
			r.cabinets = std::clamp(std::atoi(f[3].c_str()), 2, 4);
			r.players = std::clamp(std::atoi(f[4].c_str()), 1, 4);
			r.name = plain(f[5]);
			bool known = false;
			for (const Found &k : found) known |= k.address == r.address && k.port == r.port;
			if (!known && r.port > 0) found.push_back(r);
		}
		if (!any) Sleep(10);
	}
	for (const SOCKET s : socks) closesocket(s);
	// (a room on this PC answers on each of its addresses: one of them is kept, the first of the PC's own if there is one)
	std::vector<Found> out;
	for (const Found &r : found)
	{
		const bool own = r.address == "127.0.0.1" || std::find(mine.begin(), mine.end(), r.address) != mine.end();
		bool have = false;
		if (own) for (const Found &k : out) have |= k.port == r.port && (k.address == "127.0.0.1" || std::find(mine.begin(), mine.end(), k.address) != mine.end());
		if (!have) out.push_back(r);
	}
	return out;
}

// ---- the lobby: plain text over HTTPS (tools/lobby/worker.js)
//   GET    <url>/rooms?game=<game>                                    -> lines "address|port|cabinets|players|name"
//   POST   <url>/rooms?game=..&port=..&cabinets=..&players=..&name=.. -> "ok" (the address is the caller's own)
//   DELETE <url>/rooms?port=..                                        -> "ok"

namespace {
std::string base(std::string url)
{
	while (!url.empty() && (url.back() == '/' || url.back() == ' ')) url.pop_back();
	return url;
}
}

bool lobby_list(const std::string &url, const std::string &game, std::vector<Found> &rooms, std::string &error)
{
	rooms.clear();
	std::string body;
	if (!http(L"GET", base(url) + "/rooms?game=" + encode(plain(game)), body, error)) return false;
	for (const std::string &line : split(body, '\n'))
	{
		const std::vector<std::string> f = split(line, '|');
		if (f.size() < 5) continue;
		Found r;
		r.address = plain(f[0]);
		r.port = std::atoi(f[1].c_str());
		r.cabinets = std::clamp(std::atoi(f[2].c_str()), 2, 4);
		r.players = std::clamp(std::atoi(f[3].c_str()), 1, 4);
		r.name = plain(f[4]);
		r.game = game;
		if (r.port > 0 && r.port < 65536 && !r.address.empty() && rooms.size() < 64) rooms.push_back(r);
	}
	return true;
}

bool lobby_announce(const std::string &url, const Found &r, std::string &error)
{
	std::string body;
	return http(L"POST", base(url) + "/rooms?game=" + encode(plain(r.game)) + "&port=" + std::to_string(r.port) + "&cabinets=" + std::to_string(r.cabinets) +
	            "&players=" + std::to_string(r.players) + "&name=" + encode(plain(r.name)), body, error);
}

bool lobby_remove(const std::string &url, const Found &r, std::string &error)
{
	std::string body;
	return http(L"DELETE", base(url) + "/rooms?port=" + std::to_string(r.port), body, error);
}

// ---- network.log
namespace {
std::mutex g_log_lock;
std::string g_log_path, g_log_who;
void log_open()
{
	if (!g_log_path.empty()) return;
	std::string p = os::exe_path();
	const size_t slash = p.find_last_of("\\/");
	g_log_who = p.substr(slash == std::string::npos ? 0 : slash + 1);
	if (const size_t dot = g_log_who.rfind('.'); dot != std::string::npos) g_log_who.erase(dot);
	g_log_path = (slash == std::string::npos ? std::string() : p.substr(0, slash + 1)) + "network.log";
	// (the older part of a long file goes)
	if (FILE *f = std::fopen(g_log_path.c_str(), "rb"))
	{
		std::fseek(f, 0, SEEK_END);
		const long size = std::ftell(f);
		std::string keep;
		if (size > 300000)
		{
			keep.resize(100000);
			std::fseek(f, size - 100000, SEEK_SET);
			keep.resize(std::fread(keep.data(), 1, keep.size(), f));
			keep.erase(0, keep.find('\n') == std::string::npos ? 0 : keep.find('\n') + 1);
		}
		std::fclose(f);
		if (size > 300000)
			if (FILE *o = std::fopen(g_log_path.c_str(), "wb")) { std::fwrite(keep.data(), 1, keep.size(), o); std::fclose(o); }
	}
}
}

void log(const char *format, ...)
{
	char text[1024];
	va_list va;
	va_start(va, format);
	std::vsnprintf(text, sizeof text, format, va);
	va_end(va);
	std::lock_guard<std::mutex> g(g_log_lock);
	log_open();
	const os::LocalTime lt = os::local_time();
	struct { int wYear, wMonth, wDay, wHour, wMinute, wSecond, wMilliseconds; } t{lt.year, lt.month, lt.day, lt.hour, lt.minute, lt.second, lt.millisecond};
	if (FILE *f = std::fopen(g_log_path.c_str(), "a"))
	{
		std::fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d.%03d [%s] %s\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, g_log_who.c_str(), text);
		std::fclose(f);
	}
}

std::string log_tail(size_t bytes)
{
	std::lock_guard<std::mutex> g(g_log_lock);
	log_open();
	std::string out;
	if (FILE *f = std::fopen(g_log_path.c_str(), "rb"))
	{
		std::fseek(f, 0, SEEK_END);
		const long size = std::ftell(f);
		const long from = size > long(bytes) ? size - long(bytes) : 0;
		std::fseek(f, from, SEEK_SET);
		out.resize(size_t(size - from));
		out.resize(std::fread(out.data(), 1, out.size(), f));
		std::fclose(f);
		if (from && out.find('\n') != std::string::npos) out.erase(0, out.find('\n') + 1);
	}
	return out;
}

std::string wsa_text(int code)
{
	const char *what = code == 0 ? "closed by the other side"
	                 : code == WSAETIMEDOUT ? "no answer (timed out): the address or the port is not reached - a router or firewall does not let it through, or nothing is there"
	                 : code == WSAECONNREFUSED ? "refused: the PC there answers, but nothing listens on that port"
	                 : code == WSAEHOSTUNREACH ? "no way to that address"
	                 : code == WSAENETUNREACH ? "no way to that network"
	                 : code == WSAECONNRESET ? "connection ended by the other side (reset)"
	                 : code == WSAECONNABORTED ? "connection given up (no answer any more)"
	                 : code == WSAEADDRINUSE ? "the port is in use by another program"
	                 : code == WSAEACCES ? "not permitted (a firewall or security program?)"
	                 : "Windows socket error";
	return std::to_string(code) + " " + what;
}

}
