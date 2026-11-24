/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* online_posix.h -- the Windows calls of the account, updater and bug-report code, on Linux and macOS.
 *
 * Only included off Windows (DEFJAM_ONLINE_POSIX). The Windows build keeps WinHTTP, BCrypt,
 * DPAPI and ShellExecute and never sees this header. Here:
 *   - BCryptGenRandom is the system's random source (getentropy), BCryptHash SHA-256 OpenSSL's;
 *   - CryptProtectData/CryptUnprotectData keep the bytes as they are behind a marker: there is no
 *     per-user encryption service on every Linux desktop (Steam Deck's Gaming Mode has none), so the
 *     session file is protected the way other Linux programs protect theirs, by being readable by
 *     its owner only (online_posix_private(), mode 0600);
 *   - ShellExecuteA(..., "open", url, ...) opens the URL with xdg-open (open on macOS);
 *   - MultiByteToWideChar(CP_UTF8, ...) into a wchar_t buffer (wchar_t is 32-bit here, the
 *     runtime's WCHAR 16-bit, so the runtime's own function does not fit these callers). */
#ifndef DEFJAM_ONLINE_POSIX_H
#define DEFJAM_ONLINE_POSIX_H

#if !defined(_WIN32)

#include "host.h"
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- random and SHA-256 ---- */
typedef void *BCRYPT_ALG_HANDLE;
#define BCRYPT_USE_SYSTEM_PREFERRED_RNG 0x00000002u
#define BCRYPT_SHA256_ALGORITHM L"SHA256"
#define BCRYPT_SHA256_ALG_HANDLE ((BCRYPT_ALG_HANDLE)(uintptr_t)0x41u)
int online_posix_random(void *buf, size_t n);                           /* 0 on success */
int online_posix_sha256(const void *data, size_t n, unsigned char out[32]);   /* 1 on success */
#define BCryptGenRandom(alg, buf, n, flags) online_posix_random((buf), (size_t)(n))
#define BCryptOpenAlgorithmProvider(palg, id, impl, flags) ((*(palg) = BCRYPT_SHA256_ALG_HANDLE), 0)
#define BCryptCloseAlgorithmProvider(alg, flags) ((void)(alg), 0)
#define BCryptHash(alg, secret, slen, data, n, out, olen) \
    (online_posix_sha256((data), (size_t)(n), (unsigned char *)(out)) && (olen) == 32 ? 0 : -1)

/* ---- the session file ---- */
typedef struct { DWORD cbData; BYTE *pbData; } DATA_BLOB;
#define CRYPTPROTECT_UI_FORBIDDEN 0x1u
BOOL online_posix_protect(const DATA_BLOB *in, DATA_BLOB *out);
BOOL online_posix_unprotect(const DATA_BLOB *in, DATA_BLOB *out);
#define CryptProtectData(in, desc, ent, res, prompt, flags, out) online_posix_protect((in), (out))
#define CryptUnprotectData(in, desc, ent, res, prompt, flags, out) online_posix_unprotect((in), (out))
#define LocalFree(p) (free(p), (void *)0)
/* The file readable and writable by its owner only (the session token is in it). */
void online_posix_private(const char *path);

/* ---- opening a web page ---- */
#ifndef SW_SHOWNORMAL
#define SW_SHOWNORMAL 1
#endif
/* > 32 on success, as ShellExecute. */
intptr_t online_posix_open(const char *what);
#define ShellExecuteA(hwnd, verb, file, params, dir, show) online_posix_open((file))

/* ---- UTF-8 to wchar_t ---- */
int online_posix_to_wide(const char *src, wchar_t *dst, int cap);     /* characters with the NUL, 0 on failure */
int online_posix_from_wide(const wchar_t *src, char *dst, int cap);   /* bytes with the NUL, 0 on failure */
#undef MultiByteToWideChar
#define MultiByteToWideChar(cp, flags, src, n, dst, cap) online_posix_to_wide((src), (dst), (cap))

#ifdef __cplusplus
}
#endif

#endif /* !_WIN32 */
#endif /* DEFJAM_ONLINE_POSIX_H */
