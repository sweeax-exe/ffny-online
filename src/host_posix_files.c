/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The Win32 file calls of host_posix_files.h, on POSIX. Not built on Windows. */
#if !defined(_WIN32)
#define _GNU_SOURCE
#define DEFJAM_HOST_POSIX_FILES_IMPL 1
#include "host.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <stdlib.h>
#include <pthread.h>
#include <sys/stat.h>

const char *host_posix_path(const char *path, char *buf, size_t size)
{
    size_t i;
    if (!path || !size) return "";
    for (i = 0; path[i] && i + 1 < size; i++) buf[i] = path[i] == '\\' ? '/' : path[i];
    buf[i] = 0;
    return buf;
}

void host_thread_name(const char *name)
{
    char n[16];
    snprintf(n, sizeof(n), "%s", name ? name : "");
#if defined(__APPLE__)
    pthread_setname_np(n);
#else
    pthread_setname_np(pthread_self(), n);
#endif
}

FILE *host_posix_fopen(const char *p, const char *mode)
{
    char path[MAX_PATH * 2];
    return fopen(host_posix_path(p, path, sizeof(path)), mode);
}

int host_posix_rename(const char *f, const char *t)
{
    char from[MAX_PATH * 2], to[MAX_PATH * 2];
    return rename(host_posix_path(f, from, sizeof(from)), host_posix_path(t, to, sizeof(to)));
}

int host_posix_remove(const char *p)
{
    char path[MAX_PATH * 2];
    return remove(host_posix_path(p, path, sizeof(path)));
}

int host_posix_mkdir(const char *p)
{
    char path[MAX_PATH * 2];
    return mkdir(host_posix_path(p, path, sizeof(path)), 0755);
}

/* Seconds since 1970 as a FILETIME (100 ns since 1601). */
static FILETIME to_filetime(struct timespec t)
{
    FILETIME f;
    uint64_t v = ((uint64_t)t.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)t.tv_nsec / 100u;
    f.dwLowDateTime = (DWORD)v;
    f.dwHighDateTime = (DWORD)(v >> 32);
    return f;
}

static DWORD attributes_of(const struct stat *st, const char *name, int is_link)
{
    DWORD a = S_ISDIR(st->st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    if (!(st->st_mode & S_IWUSR)) a |= FILE_ATTRIBUTE_READONLY;
    if (name && name[0] == '.' && strcmp(name, ".") && strcmp(name, "..")) a |= FILE_ATTRIBUTE_HIDDEN;
    if (is_link) a |= FILE_ATTRIBUTE_REPARSE_POINT;
    return a;
}

static void fill_times(const struct stat *st, FILETIME *c, FILETIME *a, FILETIME *w)
{
#if defined(__APPLE__)
    *c = to_filetime(st->st_ctimespec); *a = to_filetime(st->st_atimespec); *w = to_filetime(st->st_mtimespec);
#else
    *c = to_filetime(st->st_ctim); *a = to_filetime(st->st_atim); *w = to_filetime(st->st_mtim);
#endif
}

typedef struct {
    DIR *dir;
    char folder[MAX_PATH];
    char pattern[MAX_PATH];
} FindState;

static BOOL find_fill(FindState *s, WIN32_FIND_DATAA *out)
{
    struct dirent *e;
    while ((e = readdir(s->dir)) != NULL) {
        char full[MAX_PATH * 2];
        struct stat st, lst;
        int link;
        if (fnmatch(s->pattern, e->d_name, 0) != 0) continue;
        snprintf(full, sizeof(full), "%s/%s", s->folder, e->d_name);
        if (stat(full, &st) != 0) continue;
        link = lstat(full, &lst) == 0 && S_ISLNK(lst.st_mode);
        memset(out, 0, sizeof(*out));
        out->dwFileAttributes = attributes_of(&st, e->d_name, link);
        fill_times(&st, &out->ftCreationTime, &out->ftLastAccessTime, &out->ftLastWriteTime);
        out->nFileSizeLow = (DWORD)((uint64_t)st.st_size);
        out->nFileSizeHigh = (DWORD)((uint64_t)st.st_size >> 32);
        snprintf(out->cFileName, sizeof(out->cFileName), "%s", e->d_name);
        return TRUE;
    }
    return FALSE;
}

HANDLE FindFirstFileA(const char *pattern, WIN32_FIND_DATAA *out)
{
    char path[MAX_PATH];
    char *slash;
    FindState *s = (FindState *)calloc(1, sizeof(*s));
    if (!s) return INVALID_HANDLE_VALUE;
    host_posix_path(pattern, path, sizeof(path));
    slash = strrchr(path, '/');
    if (slash) {
        *slash = 0;
        snprintf(s->folder, sizeof(s->folder), "%s", path[0] ? path : "/");
        snprintf(s->pattern, sizeof(s->pattern), "%s", slash + 1);
    } else {
        snprintf(s->folder, sizeof(s->folder), ".");
        snprintf(s->pattern, sizeof(s->pattern), "%s", path);
    }
    if (!strcmp(s->pattern, "*.*")) snprintf(s->pattern, sizeof(s->pattern), "*");
    s->dir = opendir(s->folder);
    if (!s->dir || !find_fill(s, out)) {
        if (s->dir) closedir(s->dir);
        free(s);
        return INVALID_HANDLE_VALUE;
    }
    return (HANDLE)s;
}

BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA *out)
{
    if (!h || h == INVALID_HANDLE_VALUE) return FALSE;
    return find_fill((FindState *)h, out);
}

BOOL FindClose(HANDLE h)
{
    FindState *s = (FindState *)h;
    if (!s || h == INVALID_HANDLE_VALUE) return FALSE;
    closedir(s->dir);
    free(s);
    return TRUE;
}

DWORD GetFileAttributesA(const char *p)
{
    char path[MAX_PATH];
    struct stat st, lst;
    const char *name;
    host_posix_path(p, path, sizeof(path));
    if (stat(path, &st) != 0) return INVALID_FILE_ATTRIBUTES;
    name = strrchr(path, '/');
    return attributes_of(&st, name ? name + 1 : path, lstat(path, &lst) == 0 && S_ISLNK(lst.st_mode));
}

BOOL GetFileAttributesExA(const char *p, GET_FILEEX_INFO_LEVELS level, void *out)
{
    char path[MAX_PATH];
    struct stat st;
    WIN32_FILE_ATTRIBUTE_DATA *d = (WIN32_FILE_ATTRIBUTE_DATA *)out;
    (void)level;
    host_posix_path(p, path, sizeof(path));
    if (!d || stat(path, &st) != 0) return FALSE;
    memset(d, 0, sizeof(*d));
    d->dwFileAttributes = GetFileAttributesA(path);
    fill_times(&st, &d->ftCreationTime, &d->ftLastAccessTime, &d->ftLastWriteTime);
    d->nFileSizeLow = (DWORD)((uint64_t)st.st_size);
    d->nFileSizeHigh = (DWORD)((uint64_t)st.st_size >> 32);
    return TRUE;
}

BOOL FileTimeToLocalFileTime(const FILETIME *in, FILETIME *out)
{
    uint64_t v;
    time_t secs;
    struct tm local;
    long offset;
    if (!in || !out) return FALSE;
    v = ((uint64_t)in->dwHighDateTime << 32) | in->dwLowDateTime;
    secs = (time_t)(v / 10000000ull) - (time_t)11644473600ll;
    if (!localtime_r(&secs, &local)) return FALSE;
    offset = local.tm_gmtoff;
    v += (uint64_t)((int64_t)offset * 10000000ll);
    out->dwLowDateTime = (DWORD)v;
    out->dwHighDateTime = (DWORD)(v >> 32);
    return TRUE;
}

BOOL CreateDirectoryA(const char *p, void *security)
{
    char path[MAX_PATH];
    (void)security;
    host_posix_path(p, path, sizeof(path));
    if (mkdir(path, 0755) == 0) return TRUE;
    SetLastError(errno == EEXIST ? ERROR_ALREADY_EXISTS : ERROR_PATH_NOT_FOUND);
    return FALSE;
}

BOOL RemoveDirectoryA(const char *p)
{
    char path[MAX_PATH];
    return rmdir(host_posix_path(p, path, sizeof(path))) == 0;
}

BOOL DeleteFileA(const char *p)
{
    char path[MAX_PATH];
    return unlink(host_posix_path(p, path, sizeof(path))) == 0;
}

BOOL CopyFileA(const char *f, const char *t, BOOL fail_if_exists)
{
    char from[MAX_PATH], to[MAX_PATH], buf[65536];
    FILE *in, *out;
    size_t n;
    BOOL ok = TRUE;
    host_posix_path(f, from, sizeof(from));
    host_posix_path(t, to, sizeof(to));
    if (fail_if_exists && access(to, F_OK) == 0) { SetLastError(ERROR_FILE_EXISTS); return FALSE; }
    in = fopen(from, "rb");
    if (!in) return FALSE;
    out = fopen(to, "wb");
    if (!out) { fclose(in); return FALSE; }
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
        if (fwrite(buf, 1, n, out) != n) { ok = FALSE; break; }
    fclose(in);
    if (fclose(out) != 0) ok = FALSE;
    return ok;
}

BOOL MoveFileExA(const char *f, const char *t, DWORD flags)
{
    char from[MAX_PATH], to[MAX_PATH];
    host_posix_path(f, from, sizeof(from));
    host_posix_path(t, to, sizeof(to));
    if (!(flags & MOVEFILE_REPLACE_EXISTING) && access(to, F_OK) == 0) { SetLastError(ERROR_ALREADY_EXISTS); return FALSE; }
    if (rename(from, to) == 0) return TRUE;
    if (errno == EXDEV && (flags & MOVEFILE_COPY_ALLOWED) && CopyFileA(from, to, FALSE)) return unlink(from) == 0;
    return FALSE;
}

#endif /* !_WIN32 */
