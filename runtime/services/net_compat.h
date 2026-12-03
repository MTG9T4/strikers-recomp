/* SPDX-License-Identifier: GPL-3.0-or-later
 * Sockets for the services area. Windows: Winsock, as before. macOS and Linux: BSD sockets behind the Winsock names
 * these files use (SOCKET, closesocket, ioctlsocket FIONBIO, WSAGetLastError and the WSAE* codes, WSAPoll), so the
 * shared code reads the same on every platform. Wire formats are untouched: Windows and POSIX players see the same
 * datagrams. Winsock-only controls (SIO_UDP_CONNRESET, SO_EXCLUSIVEADDRUSE, SIO_GET_INTERFACE_LIST) are handled where
 * they are used: BSD UDP sockets do not report ICMP resets on unconnected sockets, a bind without SO_REUSEADDR is
 * already exclusive, and the interface list comes from getifaddrs (svc_interface_list). */
#ifndef STRIKERS_NET_COMPAT_H
#define STRIKERS_NET_COMPAT_H
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include "plat.h"
#include "svc_posix.h"
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <fcntl.h>
#include <signal.h>
#include <net/if.h>
#include <ifaddrs.h>
#include <errno.h>
#include <unistd.h>

typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
typedef unsigned long u_long;
#ifndef MAKEWORD
#define MAKEWORD(a, b) ((WORD)(((BYTE)(a)) | ((WORD)((BYTE)(b))) << 8))
#endif
typedef struct { WORD wVersion, wHighVersion; } WSADATA;
/* Every socket path starts here, so this is where a write to a peer that has gone stops raising SIGPIPE (Winsock has
 * no such signal; the default action would end the game). macOS also gets SO_NOSIGPIPE per socket (svc_nosigpipe). */
static inline int WSAStartup(WORD version, WSADATA *w) {
    static volatile LONG once;
    if (!InterlockedExchange(&once, 1)) signal(SIGPIPE, SIG_IGN);
    if (w) w->wVersion = w->wHighVersion = version;
    return 0;
}
static inline int WSACleanup(void) { return 0; }
static inline int WSAGetLastError(void) { return errno; }
static inline void WSASetLastError(int e) { errno = e; }
static inline int closesocket(SOCKET s) { return close(s); }
static inline int ioctlsocket(SOCKET s, long cmd, u_long *arg) {
    if (cmd == (long)FIONBIO) {
        int flags = fcntl(s, F_GETFL, 0);
        if (flags < 0) return SOCKET_ERROR;
        return fcntl(s, F_SETFL, *arg ? flags | O_NONBLOCK : flags & ~O_NONBLOCK) < 0 ? SOCKET_ERROR : 0;
    }
    int v = 0, r = ioctl(s, (unsigned long)cmd, &v);
    if (!r) *arg = (u_long)v;
    return r;
}
static inline void svc_nosigpipe(SOCKET s) {
#ifdef SO_NOSIGPIPE
    int yes = 1; setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes);
#else
    (void)s;
#endif
}
#define InetPtonA inet_pton
#define InetNtopA inet_ntop
typedef struct pollfd WSAPOLLFD;
#define WSAPoll poll
#define WSAEWOULDBLOCK EWOULDBLOCK
#define WSAEINPROGRESS EINPROGRESS
#define WSAEALREADY EALREADY
#define WSAECONNREFUSED ECONNREFUSED
#define WSAECONNRESET ECONNRESET
#define WSAETIMEDOUT ETIMEDOUT
#define WSAENETUNREACH ENETUNREACH
#define WSAEHOSTUNREACH EHOSTUNREACH
#define WSAENETDOWN ENETDOWN
#define WSAENOTCONN ENOTCONN
#define WSAEADDRINUSE EADDRINUSE
#define WSAEADDRNOTAVAIL EADDRNOTAVAIL
#define WSAEMSGSIZE EMSGSIZE
#define WSAENOBUFS ENOBUFS
#define WSAEACCES EACCES
#define WSAEINVAL EINVAL
#define WSAEINTR EINTR
#define WSAENOTSOCK ENOTSOCK
#define WSAEISCONN EISCONN
#define WSAESHUTDOWN ESHUTDOWN
#ifndef IFF_POINTTOPOINT
#define IFF_POINTTOPOINT IFF_POINTOPOINT       /* Winsock's spelling */
#endif

/* SIO_GET_INTERFACE_LIST's record, filled from getifaddrs: the IPv4 address, netmask and flags (IFF_UP, IFF_BROADCAST,
 * IFF_POINTTOPOINT as <net/if.h> numbers them) of each interface. Returns the bytes written, as WSAIoctl reports them. */
typedef union { struct sockaddr Address; struct sockaddr_in AddressIn; } sockaddr_gen;
typedef struct { u_long iiFlags; sockaddr_gen iiAddress, iiBroadcastAddress, iiNetmask; } INTERFACE_INFO;
/* BSD kernels hand out netmasks with a short sa_len (the trailing zero bytes left off): copy only what is there */
static inline void svc_sockaddr_in(struct sockaddr_in *out, const struct sockaddr *in) {
    size_t n = sizeof *out;
#ifdef PLAT_MACOS
    if (in->sa_len < n) n = in->sa_len;
#endif
    memset(out, 0, sizeof *out);
    memcpy(out, in, n);
    out->sin_family = AF_INET;
}
static inline int svc_interface_list(INTERFACE_INFO *out, unsigned cap, DWORD *bytes) {
    struct ifaddrs *list = NULL;
    unsigned n = 0;
    *bytes = 0;
    if (getifaddrs(&list)) return SOCKET_ERROR;
    for (struct ifaddrs *i = list; i && n < cap; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !i->ifa_netmask) continue;
        memset(&out[n], 0, sizeof out[n]);
        out[n].iiFlags = i->ifa_flags;
        svc_sockaddr_in(&out[n].iiAddress.AddressIn, i->ifa_addr);
        svc_sockaddr_in(&out[n].iiNetmask.AddressIn, i->ifa_netmask);
        if ((i->ifa_flags & IFF_BROADCAST) && i->ifa_broadaddr) svc_sockaddr_in(&out[n].iiBroadcastAddress.AddressIn, i->ifa_broadaddr);
        n++;
    }
    freeifaddrs(list);
    *bytes = n * (DWORD)sizeof(INTERFACE_INFO);
    return 0;
}
#endif
#endif
