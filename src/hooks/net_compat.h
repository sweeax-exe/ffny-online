/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* net_compat.h -- the Winsock names the online code uses, on Linux and macOS (BSD sockets).
 *
 * The online code was written against Winsock. On Windows this header is <winsock2.h> and
 * <ws2tcpip.h> and nothing else, so the Windows build is unchanged. Elsewhere it maps the
 * handful of Winsock calls and constants the code uses onto BSD sockets:
 *   - SOCKET is an int, INVALID_SOCKET -1, closesocket() close();
 *   - ioctlsocket(s, FIONBIO, &on) sets O_NONBLOCK;
 *   - WSAStartup/WSACleanup do nothing;
 *   - WSAIoctl only knows SIO_UDP_CONNRESET, which BSD sockets do not need (an unconnected UDP
 *     socket never reports a peer's ICMP port-unreachable; a connected one reports it as
 *     ECONNREFUSED, which net_recv_soft_error() treats like WSAECONNRESET on Windows);
 *   - select()'s first argument, ignored by Winsock, is the descriptor limit here: the macro
 *     passes FD_SETSIZE so a Winsock-style select(0, ...) works;
 *   - WSAGetLastError() is errno, with the WSAE* names the code compares against. */
#ifndef DEFJAM_NET_COMPAT_H
#define DEFJAM_NET_COMPAT_H

#if defined(_WIN32)

#include <winsock2.h>
#include <ws2tcpip.h>

#else

#include "host.h"           /* the runtime's Win32 vocabulary (DWORD, MAKEWORD, ...) */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

typedef int SOCKET;
typedef unsigned long u_long;
#ifndef INVALID_SOCKET
#define INVALID_SOCKET (-1)
#endif
#ifndef SOCKET_ERROR
#define SOCKET_ERROR (-1)
#endif
typedef struct { unsigned short wVersion, wHighVersion; char szDescription[257], szSystemStatus[129]; } WSADATA;

#define WSAEWOULDBLOCK  EWOULDBLOCK
#define WSAEINPROGRESS  EINPROGRESS
#define WSAEALREADY     EALREADY
#define WSAECONNRESET   ECONNRESET
#define WSAECONNREFUSED ECONNREFUSED
#define WSAEMSGSIZE     EMSGSIZE
#define WSAETIMEDOUT    ETIMEDOUT
#define WSAEINTR        EINTR
#define WSAENETUNREACH  ENETUNREACH
#define WSAEHOSTUNREACH EHOSTUNREACH
#define WSAEADDRINUSE   EADDRINUSE

#define SD_RECEIVE SHUT_RD
#define SD_SEND    SHUT_WR
#define SD_BOTH    SHUT_RDWR

#define IOC_VENDOR 0x18000000u
#define _WSAIOW(x, y) (0x80000000u | (x) | (y))

static inline int WSAStartup(unsigned short version, WSADATA *data) { (void)version; if (data) data->wVersion = 0x0202; return 0; }
static inline int WSACleanup(void) { return 0; }
static inline int WSAGetLastError(void) { return errno; }
static inline int closesocket(SOCKET s) { return close(s); }

static inline int ioctlsocket(SOCKET s, unsigned long cmd, u_long *arg)
{
    if (cmd == (unsigned long)FIONBIO) {
        int flags = fcntl(s, F_GETFL, 0);
        if (flags < 0) return -1;
        flags = (arg && *arg) ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
        return fcntl(s, F_SETFL, flags) < 0 ? -1 : 0;
    }
    if (cmd == (unsigned long)FIONREAD) {
        int n = 0;
        int r = ioctl(s, FIONREAD, &n);
        if (arg) *arg = (u_long)(n > 0 ? n : 0);
        return r;
    }
    errno = EINVAL;
    return -1;
}

/* Only SIO_UDP_CONNRESET is used: nothing to do on BSD sockets (see the top of this file). */
static inline int WSAIoctl(SOCKET s, unsigned long code, void *in, unsigned long in_len, void *out,
                           unsigned long out_len, DWORD *ret, void *overlapped, void *completion)
{
    (void)s; (void)code; (void)in; (void)in_len; (void)out; (void)out_len; (void)overlapped; (void)completion;
    if (ret) *ret = 0;
    return 0;
}

/* Winsock ignores select()'s first argument; BSD needs the highest descriptor + 1. */
#define select(n, r, w, e, t) select(FD_SETSIZE, (r), (w), (e), (t))

#endif /* _WIN32 */

/* A receive error that only means "nothing usable arrived": on Windows a WSAECONNRESET from an
 * earlier send's ICMP, elsewhere also ECONNREFUSED on a connected UDP socket. */
static inline int net_recv_soft_error(int e)
{
#if defined(_WIN32)
    return e == WSAEWOULDBLOCK || e == WSAECONNRESET || e == WSAEMSGSIZE;
#else
    return e == EWOULDBLOCK || e == EAGAIN || e == ECONNRESET || e == ECONNREFUSED || e == EINTR || e == EMSGSIZE;
#endif
}

#endif /* DEFJAM_NET_COMPAT_H */
