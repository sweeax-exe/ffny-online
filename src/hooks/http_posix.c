/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* HTTPS on Linux and macOS through libcurl (http_posix.h). Built only with online play there (DEFJAM_ONLINE_POSIX). */
#if !defined(_WIN32) && DEFJAM_ONLINE_POSIX
#include "http_posix.h"
#include "updater.h"
#include "online_platform.h"
#include <curl/curl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static pthread_once_t s_once = PTHREAD_ONCE_INIT;
/* Where this computer keeps the certificates it trusts: the libcurl the Linux setup links is not tied to one
 * distribution. NULL: libcurl's own setting (macOS, or a system library). */
static const char *s_certificates;
static void global_init(void)
{
#if defined(__APPLE__)
    curl_global_init(CURL_GLOBAL_DEFAULT);
    if (getenv("SSL_CERT_FILE")) s_certificates = getenv("SSL_CERT_FILE");      /* else macOS's own list */
#else
    static const char *const files[] = { "/etc/ssl/certs/ca-certificates.crt",              /* SteamOS, Arch, Debian, Ubuntu */
                                         "/etc/pki/tls/certs/ca-bundle.crt",                /* Fedora */
                                         "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", "/etc/ssl/ca-bundle.pem" };
    size_t i;
    curl_global_init(CURL_GLOBAL_DEFAULT);
    if (getenv("SSL_CERT_FILE")) s_certificates = getenv("SSL_CERT_FILE");
    for (i = 0; !s_certificates && i < sizeof(files) / sizeof(files[0]); i++)
        if (access(files[i], R_OK) == 0) s_certificates = files[i];
#endif
}

typedef struct {
    const HttpRequest *r;
    int n;
    int stopped;
} Sink;

static size_t on_data(char *data, size_t one, size_t count, void *user)
{
    Sink *s = (Sink *)user;
    size_t bytes = one * count;
    if (s->r->sink) {
        if (s->r->sink(s->r->ctx, data, (unsigned)bytes)) { s->stopped = 1; return 0; }
        s->n += (int)bytes;
        return bytes;
    }
    if (s->r->buf && s->r->size > 1) {
        size_t room = (size_t)(s->r->size - 1 - s->n);
        size_t take = bytes < room ? bytes : room;
        memcpy(s->r->buf + s->n, data, take);
        s->n += (int)take;
        s->r->buf[s->n] = 0;
    }
    return bytes;       /* WinHTTP's loop stops reading when the buffer is full; the rest is dropped */
}

static int on_progress(void *user, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un)
{
    const HttpRequest *r = (const HttpRequest *)user;
    (void)dt; (void)dn; (void)ut; (void)un;
    return r->cancel && r->cancel->canceled ? 1 : 0;
}

void http_posix_cancel(HttpCancel *c)
{
    if (c) __atomic_store_n(&c->canceled, 1, __ATOMIC_SEQ_CST);
}

/* The game's own name, with the system and the build behind it: the account service takes any text after the prefix and
 * can tell a Linux or Mac player's game by it (the match reports' platform). */
static char s_agent[64];
static pthread_once_t s_agent_once = PTHREAD_ONCE_INIT;
static void name_agent(void)
{
    snprintf(s_agent, sizeof(s_agent), "FFNY-Online-Launcher/1 (" ONLINE_PLATFORM_NAME "; build %d)", updater_local_build());
}
static const char *game_agent(void) { pthread_once(&s_agent_once, name_agent); return s_agent; }

int http_posix_request(const HttpRequest *r, int *len)
{
    CURL *c;
    CURLcode rc;
    struct curl_slist *list = NULL;
    char url[2048];
    long status = 0;
    Sink s;
    int connect_ms = r->connect_ms > 0 ? r->connect_ms : 5000;
    int receive_ms = r->receive_ms > 0 ? r->receive_ms : 15000;
    if (len) *len = 0;
    if (r->buf && r->size > 0) r->buf[0] = 0;
    pthread_once(&s_once, global_init);
    c = curl_easy_init();
    if (!c) return 0;
    snprintf(url, sizeof(url), "%s://%s:%d%s", r->secure ? "https" : "http", r->host, r->port,
             r->path && r->path[0] == '/' ? r->path : "/");
    curl_easy_setopt(c, CURLOPT_URL, url);
    if (s_certificates) curl_easy_setopt(c, CURLOPT_CAINFO, s_certificates);
    curl_easy_setopt(c, CURLOPT_USERAGENT, r->user_agent ? r->user_agent : game_agent());
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, (long)(2 * connect_ms));     /* resolve + connect */
    /* WinHTTP's receive timeout is per wait: here a transfer that moves under one byte a second for
     * that long is dropped. */
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, (long)((receive_ms + 999) / 1000));
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);       /* WinHTTP follows redirects; the services send none */
    if (r->no_proxy) curl_easy_setopt(c, CURLOPT_NOPROXY, "*");
    if (r->method && strcmp(r->method, "GET") && strcmp(r->method, "POST"))
        curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, r->method);
    if (r->body || (r->method && !strcmp(r->method, "POST"))) {
        curl_easy_setopt(c, CURLOPT_POST, 1L);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, r->body ? (const char *)r->body : "");
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)(r->body ? r->body_len : 0));
        if (r->method && strcmp(r->method, "POST")) curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, r->method);
    }
    list = curl_slist_append(list, "Expect:");      /* WinHTTP sends the body at once, no 100-continue */
    if ((r->body || (r->method && !strcmp(r->method, "POST"))) && (!r->headers || !strstr(r->headers, "Content-Type:")))
        list = curl_slist_append(list, "Content-Type:");   /* only the caller's type, never curl's form type */
    if (r->headers) {
        const char *p = r->headers;
        while (*p) {
            const char *e = strstr(p, "\r\n");
            size_t n = e ? (size_t)(e - p) : strlen(p);
            if (n > 0 && n < 1024) {
                char line[1024];
                memcpy(line, p, n);
                line[n] = 0;
                list = curl_slist_append(list, line);
            }
            if (!e) break;
            p = e + 2;
        }
    }
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, list);
    s.r = r; s.n = 0; s.stopped = 0;
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &s);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, (void *)r);
    rc = curl_easy_perform(c);
    if (rc == CURLE_OK || (rc == CURLE_WRITE_ERROR && s.stopped))
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    else if (rc != CURLE_ABORTED_BY_CALLBACK && getenv("RECOMP_HTTP_DEBUG"))
        fprintf(stderr, "[HTTP] %s %s: %s\n", r->method ? r->method : "GET", url, curl_easy_strerror(rc));
    if (r->cancel && r->cancel->canceled) status = 0;
    curl_slist_free_all(list);
    curl_easy_cleanup(c);
    if (len) *len = s.n;
    return (int)status;
}

#endif /* !_WIN32 */
