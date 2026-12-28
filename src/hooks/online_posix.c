/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The helpers of online_posix.h: only where online play is built with them (not on Windows). */
#if !defined(_WIN32) && DEFJAM_ONLINE_POSIX
#include "online_posix.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#if defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#include <mach-o/dyld.h>
#include <sys/random.h>        /* getentropy */
#else
#include <openssl/evp.h>
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

int online_posix_random(void *buf, size_t n)
{
    unsigned char *p = (unsigned char *)buf;
    while (n > 0) {
        size_t k = n > 256 ? 256 : n;
        if (getentropy(p, k) != 0) return -1;
        p += k;
        n -= k;
    }
    return 0;
}

#if defined(__APPLE__)
struct OnlineSha256 { CC_SHA256_CTX ctx; };
OnlineSha256 *online_sha256_begin(void)
{
    OnlineSha256 *h = (OnlineSha256 *)malloc(sizeof(*h));
    if (h) CC_SHA256_Init(&h->ctx);
    return h;
}
void online_sha256_add(OnlineSha256 *h, const void *data, size_t n)
{
    const unsigned char *p = (const unsigned char *)data;
    while (n > 0) {             /* a piece's length is 32 bits there */
        CC_LONG k = n > 0x40000000u ? 0x40000000u : (CC_LONG)n;
        CC_SHA256_Update(&h->ctx, p, k);
        p += k;
        n -= k;
    }
}
int online_sha256_end(OnlineSha256 *h, unsigned char out[32])
{
    unsigned char digest[32];
    if (!h) return 0;
    CC_SHA256_Final(digest, &h->ctx);
    if (out) memcpy(out, digest, 32);
    free(h);
    return 1;
}
#else
struct OnlineSha256 { EVP_MD_CTX *ctx; int ok; };
OnlineSha256 *online_sha256_begin(void)
{
    OnlineSha256 *h = (OnlineSha256 *)calloc(1, sizeof(*h));
    if (!h) return NULL;
    h->ctx = EVP_MD_CTX_new();
    h->ok = h->ctx && EVP_DigestInit_ex(h->ctx, EVP_sha256(), NULL) == 1;
    if (!h->ok) { EVP_MD_CTX_free(h->ctx); free(h); return NULL; }
    return h;
}
void online_sha256_add(OnlineSha256 *h, const void *data, size_t n)
{
    if (EVP_DigestUpdate(h->ctx, data, n) != 1) h->ok = 0;
}
int online_sha256_end(OnlineSha256 *h, unsigned char out[32])
{
    unsigned char digest[32];
    unsigned int len = 0;
    int ok;
    if (!h) return 0;
    ok = h->ok && EVP_DigestFinal_ex(h->ctx, digest, &len) == 1 && len == 32;
    if (ok && out) memcpy(out, digest, 32);
    EVP_MD_CTX_free(h->ctx);
    free(h);
    return ok;
}
#endif

int online_posix_sha256(const void *data, size_t n, unsigned char out[32])
{
    OnlineSha256 *h = online_sha256_begin();
    if (!h) return 0;
    online_sha256_add(h, data, n);
    return online_sha256_end(h, out);
}

static const char k_marker[8] = { 'F', 'F', 'N', 'Y', 'P', 'O', 'S', '1' };

BOOL online_posix_protect(const DATA_BLOB *in, DATA_BLOB *out)
{
    out->pbData = (BYTE *)malloc(sizeof(k_marker) + in->cbData);
    if (!out->pbData) return FALSE;
    memcpy(out->pbData, k_marker, sizeof(k_marker));
    memcpy(out->pbData + sizeof(k_marker), in->pbData, in->cbData);
    out->cbData = (DWORD)(sizeof(k_marker) + in->cbData);
    return TRUE;
}

BOOL online_posix_unprotect(const DATA_BLOB *in, DATA_BLOB *out)
{
    if (in->cbData < sizeof(k_marker) || memcmp(in->pbData, k_marker, sizeof(k_marker))) return FALSE;
    out->cbData = in->cbData - (DWORD)sizeof(k_marker);
    out->pbData = (BYTE *)malloc(out->cbData ? out->cbData : 1);
    if (!out->pbData) return FALSE;
    memcpy(out->pbData, in->pbData + sizeof(k_marker), out->cbData);
    return TRUE;
}

FILE *online_posix_private_file(const char *p)
{
    char path[MAX_PATH * 2];
    int fd = open(host_posix_path(p, path, sizeof(path)), O_WRONLY | O_CREAT | O_CLOEXEC, S_IRUSR | S_IWUSR);
    FILE *f;
    if (fd < 0) return NULL;
    /* a file that was there keeps its mode through open(): take it away from the others before anything is written */
    if (fchmod(fd, S_IRUSR | S_IWUSR) != 0 || ftruncate(fd, 0) != 0 || !(f = fdopen(fd, "wb"))) { close(fd); return NULL; }
    return f;
}

int online_posix_program(char *out, int size)
{
#if defined(__APPLE__)
    char raw[PATH_MAX], real[PATH_MAX];
    uint32_t n = sizeof(raw);
    if (_NSGetExecutablePath(raw, &n) || !realpath(raw, real) || strlen(real) >= (size_t)size) return 0;
    snprintf(out, (size_t)size, "%s", real);
    return 1;
#else
    ssize_t n = readlink("/proc/self/exe", out, (size_t)size - 1);
    if (n <= 0) return 0;
    out[n] = 0;
    return 1;
#endif
}

int online_posix_stderr_file(char *out, int size)
{
    struct stat st;
    if (fstat(STDERR_FILENO, &st) != 0 || !S_ISREG(st.st_mode)) return 0;
#if defined(__APPLE__)
    {
        char path[PATH_MAX];
        if (fcntl(STDERR_FILENO, F_GETPATH, path) == -1 || strlen(path) >= (size_t)size) return 0;
        snprintf(out, (size_t)size, "%s", path);
        return 1;
    }
#else
    {
        ssize_t n = readlink("/proc/self/fd/2", out, (size_t)size - 1);
        if (n <= 0 || out[0] != '/') return 0;
        out[n] = 0;
        return 1;
    }
#endif
}

intptr_t online_posix_open(const char *what)
{
    pid_t pid;
    if (!what || !*what) return 0;
    pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        /* a grandchild does the work, so nobody is left to reap */
        if (fork() == 0) {
            int fd;
            for (fd = 3; fd < 256; fd++) close(fd);
#if defined(__APPLE__)
            execlp("open", "open", what, (char *)NULL);
#else
            execlp("xdg-open", "xdg-open", what, (char *)NULL);
#endif
            _exit(127);
        }
        _exit(0);
    }
    waitpid(pid, NULL, 0);
    return 33;
}

int online_posix_to_wide(const char *src, wchar_t *dst, int cap)
{
    const unsigned char *s = (const unsigned char *)src;
    int n = 0;
    if (!src || !dst || cap <= 0) return 0;
    while (*s) {
        unsigned cp;
        int more;
        if (*s < 0x80) { cp = *s++; more = 0; }
        else if ((*s & 0xE0) == 0xC0) { cp = *s++ & 0x1Fu; more = 1; }
        else if ((*s & 0xF0) == 0xE0) { cp = *s++ & 0x0Fu; more = 2; }
        else if ((*s & 0xF8) == 0xF0) { cp = *s++ & 0x07u; more = 3; }
        else return 0;
        while (more--) {
            if ((*s & 0xC0) != 0x80) return 0;
            cp = cp << 6 | (*s++ & 0x3Fu);
        }
        if (n >= cap - 1) return 0;
        dst[n++] = (wchar_t)cp;
    }
    dst[n++] = 0;
    return n;
}

int online_posix_from_wide(const wchar_t *src, char *dst, int cap)
{
    int n = 0;
    if (!src || !dst || cap <= 0) return 0;
    for (; *src; src++) {
        unsigned cp = (unsigned)*src;
        unsigned char b[4];
        int k, len;
        if (cp < 0x80) { b[0] = (unsigned char)cp; len = 1; }
        else if (cp < 0x800) { b[0] = (unsigned char)(0xC0 | cp >> 6); b[1] = (unsigned char)(0x80 | (cp & 0x3F)); len = 2; }
        else if (cp < 0x10000) { b[0] = (unsigned char)(0xE0 | cp >> 12); b[1] = (unsigned char)(0x80 | (cp >> 6 & 0x3F));
                                 b[2] = (unsigned char)(0x80 | (cp & 0x3F)); len = 3; }
        else { b[0] = (unsigned char)(0xF0 | cp >> 18); b[1] = (unsigned char)(0x80 | (cp >> 12 & 0x3F));
               b[2] = (unsigned char)(0x80 | (cp >> 6 & 0x3F)); b[3] = (unsigned char)(0x80 | (cp & 0x3F)); len = 4; }
        if (n + len >= cap) return 0;
        for (k = 0; k < len; k++) dst[n++] = (char)b[k];
    }
    dst[n++] = 0;
    return n;
}

#endif /* !_WIN32 */
