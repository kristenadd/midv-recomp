// Sockets the same on every platform: Winsock on Windows, BSD sockets elsewhere, under Winsock's names (the network
// code was written against Winsock). Include this instead of <winsock2.h>.
#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <chrono>
#include <thread>

using SOCKET = int;
using u_long = unsigned long;
using BOOL = int;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
constexpr SOCKET INVALID_SOCKET = -1;
constexpr int SOCKET_ERROR = -1;

struct WSADATA { int unused; };
#define MAKEWORD(a, b) ((unsigned short)(((unsigned char)(a)) | ((unsigned short)((unsigned char)(b))) << 8))
// (a send on a socket the other side closed must give an error, not end the program: SIGPIPE ignored)
inline int WSAStartup(unsigned short, WSADATA *) { std::signal(SIGPIPE, SIG_IGN); return 0; }
inline int WSACleanup() { return 0; }
inline int WSAGetLastError() { return errno; }
inline int closesocket(SOCKET s) { return ::close(s); }
inline int ioctlsocket(SOCKET s, unsigned long cmd, u_long *arg)
{
	int v = int(*arg);
	return ::ioctl(s, cmd, &v);
}
inline void Sleep(unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

#define WSAEWOULDBLOCK EWOULDBLOCK
#define WSAEINPROGRESS EINPROGRESS
#define WSAETIMEDOUT ETIMEDOUT
#define WSAECONNREFUSED ECONNREFUSED
#define WSAEHOSTUNREACH EHOSTUNREACH
#define WSAENETUNREACH ENETUNREACH
#define WSAECONNRESET ECONNRESET
#define WSAECONNABORTED ECONNABORTED
#define WSAEADDRINUSE EADDRINUSE
#define WSAEACCES EACCES
#define WSAEMSGSIZE EMSGSIZE
#endif

// waits up to `usec` for a non-blocking connect() to finish: true when connected, else `code` is the socket error
// (WSAETIMEDOUT when nothing happened). Windows marks a failed connect in the exception set and BSD sockets as
// writable; SO_ERROR says which it was on both.
inline bool sock_connect_wait(SOCKET s, long usec, int &code)
{
	fd_set w, e;
	FD_ZERO(&w); FD_SET(s, &w);
	FD_ZERO(&e); FD_SET(s, &e);
	timeval tv{};
	tv.tv_sec = usec / 1000000;
	tv.tv_usec = decltype(tv.tv_usec)(usec % 1000000);
	code = WSAETIMEDOUT;
	if (select(int(s) + 1, nullptr, &w, &e, &tv) < 1) return false;
	int err = 0;
	socklen_t len = sizeof err;
	getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&err), &len);
	if (FD_ISSET(s, &w) && err == 0) return true;
	if (err) code = err;
	return false;
}
