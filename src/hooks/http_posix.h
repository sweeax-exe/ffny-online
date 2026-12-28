/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* http_posix.h -- HTTPS for the online code on Linux and macOS (libcurl), standing in for WinHTTP.
 *
 * The Windows build keeps WinHTTP and never compiles this. One call is one request, as WinHTTP's
 * open/connect/send/receive sequence is in account.c and updater.c: the caller names the host,
 * port and whether TLS is used (tests talk plain HTTP to a local service), the method and path,
 * extra header lines ("Name: value\r\n" each), an optional body, and how long each wait may take.
 * The answer goes to a buffer (NUL-terminated, the byte count in *len) or to a sink callback.
 * TLS uses the system's certificate store, as WinHTTP does on Windows. */
#ifndef DEFJAM_HTTP_POSIX_H
#define DEFJAM_HTTP_POSIX_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A request another thread may cancel (account_cancel_call): http_posix_cancel() makes the
 * transfer stop at its next progress callback; the request then returns 0. */
typedef struct HttpCancel { volatile int canceled; } HttpCancel;

typedef struct HttpRequest {
    const char *host;           /* "play.defjam.online" or "127.0.0.1" */
    int port;                   /* 443, 80, ... */
    int secure;                 /* 1: https */
    int no_proxy;               /* 1: never through a proxy (local test services) */
    const char *method;         /* "GET", "POST", "DELETE", ... */
    const char *path;           /* "/api/me?x=1" */
    const char *headers;        /* NULL or "Name: value\r\n" lines */
    const void *body;
    size_t body_len;
    int connect_ms;             /* WinHTTP's resolve+connect timeouts; 0: 5000 */
    int send_ms;                /* the send timeout; 0: 10000 */
    int receive_ms;             /* the longest wait for more of the answer; 0: 15000 */
    char *buf;                  /* the answer, NUL-terminated, at most size-1 bytes kept */
    int size;
    int (*sink)(void *ctx, const char *data, unsigned n);   /* or each piece to this; nonzero stops */
    void *ctx;
    HttpCancel *cancel;         /* NULL: not cancelable */
    const char *user_agent;     /* NULL: "FFNY-Online-Launcher/1 (Linux; build N)" */
} HttpRequest;

/* The HTTP status, or 0 when the service could not be reached, the transfer failed or was
 * canceled. *len (if given) is the number of answer bytes kept in buf or passed to the sink. */
int http_posix_request(const HttpRequest *r, int *len);
void http_posix_cancel(HttpCancel *c);

#ifdef __cplusplus
}
#endif

#endif /* DEFJAM_HTTP_POSIX_H */
