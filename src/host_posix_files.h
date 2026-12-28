/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* host_posix_files.h -- the Win32 file calls FFNY Online's own files use, on Linux and macOS.
 *
 * Included by host.h off Windows only, after the runtime's win32_compat.h (which has threads,
 * events, locks, atomics and clocks). These are the folder walk, file attributes and a few CRT
 * names. Paths may be written the Windows way: every function here turns '\' into '/' first,
 * since the online code builds its paths with "\\" and the files it names never contain one.
 * On Windows none of this is compiled: the real <windows.h> is used and behaves as before. */
#ifndef DEFJAM_HOST_POSIX_FILES_H
#define DEFJAM_HOST_POSIX_FILES_H

#if !defined(_WIN32)

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef INVALID_HANDLE_VALUE
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#endif
#ifndef INVALID_FILE_ATTRIBUTES
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#endif
#ifndef FILE_ATTRIBUTE_REPARSE_POINT
#define FILE_ATTRIBUTE_REPARSE_POINT 0x00000400u
#endif
#ifndef MOVEFILE_REPLACE_EXISTING
#define MOVEFILE_REPLACE_EXISTING 0x00000001u
#define MOVEFILE_COPY_ALLOWED     0x00000002u
#define MOVEFILE_WRITE_THROUGH    0x00000008u
#endif

typedef struct {
    DWORD    dwFileAttributes;
    FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD    nFileSizeHigh, nFileSizeLow;
    DWORD    dwReserved0, dwReserved1;
    char     cFileName[MAX_PATH];
    char     cAlternateFileName[14];
} WIN32_FIND_DATAA;

typedef struct {
    DWORD    dwFileAttributes;
    FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD    nFileSizeHigh, nFileSizeLow;
} WIN32_FILE_ATTRIBUTE_DATA;

typedef enum { GetFileExInfoStandard = 0 } GET_FILEEX_INFO_LEVELS;

/* "C:\x\*" style patterns: the folder part, then a pattern with * and ? (fnmatch). */
HANDLE FindFirstFileA(const char *pattern, WIN32_FIND_DATAA *out);
BOOL   FindNextFileA(HANDLE h, WIN32_FIND_DATAA *out);
BOOL   FindClose(HANDLE h);
DWORD  GetFileAttributesA(const char *path);
BOOL   GetFileAttributesExA(const char *path, GET_FILEEX_INFO_LEVELS level, void *out);
BOOL   FileTimeToLocalFileTime(const FILETIME *in, FILETIME *out);
BOOL   CreateDirectoryA(const char *path, void *security);
BOOL   RemoveDirectoryA(const char *path);
BOOL   DeleteFileA(const char *path);
BOOL   MoveFileExA(const char *from, const char *to, DWORD flags);
BOOL   CopyFileA(const char *from, const char *to, BOOL fail_if_exists);

/* Names the calling thread (pthread_setname_np; at most 15 characters on Linux). */
void host_thread_name(const char *name);

/* The path with every '\' turned into '/', in `buf` (returned). */
const char *host_posix_path(const char *path, char *buf, size_t size);

/* fopen, rename and remove with the path fixed the same way. C files only: a C++ <cstdio> pulled in
 * after this header would see the macro in its own declarations. */
FILE *host_posix_fopen(const char *path, const char *mode);
int   host_posix_rename(const char *from, const char *to);
int   host_posix_remove(const char *path);
int   host_posix_mkdir(const char *path);
#if !defined(__cplusplus) && !defined(DEFJAM_HOST_POSIX_FILES_IMPL)
#define fopen(p, m)  host_posix_fopen((p), (m))
#define rename(a, b) host_posix_rename((a), (b))
#define remove(p)    host_posix_remove((p))
#endif
#define _mkdir(p)    host_posix_mkdir((p))

static inline LONG64 InterlockedExchange64(volatile LONG64 *p, LONG64 v)
{ return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }

#ifndef _strdup
#define _strdup strdup
#endif
#define _fseeki64 fseeko
#define _ftelli64 ftello
static inline int localtime_s(struct tm *out, const time_t *t) { return localtime_r(t, out) ? 0 : 1; }
static inline int gmtime_s(struct tm *out, const time_t *t) { return gmtime_r(t, out) ? 0 : 1; }

#ifdef __cplusplus
}
#endif

#endif /* !_WIN32 */
#endif /* DEFJAM_HOST_POSIX_FILES_H */
