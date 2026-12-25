/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "tgl_e2e_store.h"

#define PATH_CAP 1100

static int tmp_path(const char *path, char *out)
{
    int n = path ? snprintf(out, PATH_CAP, "%s.tmp", path) : -1;
    return n > 4 && n < PATH_CAP;
}

static int sync_dir(const char *path)
{
    char dir[PATH_CAP];
    char *slash;
    int fd, rc;
    if (snprintf(dir, sizeof dir, "%s", path) >= (int)sizeof dir)
        return -1;
    slash = strrchr(dir, '/');
    if (!slash)
        strcpy(dir, ".");
    else if (slash == dir)
        strcpy(dir, "/");
    else
        *slash = 0;
    fd = open(dir, O_RDONLY);
    if (fd < 0)
        return -1;
    rc = fsync(fd);
    close(fd);
    return rc;
}

int tgl_e2e_store_save(const char *path, const uint8_t key[TGL_CACHE_KEY_LEN], const char *context, const uint8_t *plain, size_t n)
{
    char tmp[PATH_CAP];
    uint8_t *box = NULL;
    size_t bn = 0, off = 0;
    int fd, ok;
    if (!tmp_path(path, tmp) || n > TGL_E2E_FILE_MAX - TGL_CACHE_OVERHEAD)
        return TGL_ERR_ARG;
    if (tgl_cache_seal(key, context, plain, n, &box, &bn) != TGL_OK)
        return TGL_ERR_CRYPTO;
    unlink(tmp);
    fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    ok = fd >= 0;
    while (ok && off < bn) {
        ssize_t w = write(fd, box + off, bn - off);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            ok = 0;
        else
            off += (size_t)w;
    }
    if (ok && fsync(fd) != 0)
        ok = 0;
    if (fd >= 0 && close(fd) != 0)
        ok = 0;
    free(box);
    if (ok && rename(tmp, path) != 0)
        ok = 0;
    if (ok && sync_dir(path) != 0)
        ok = 0;
    if (!ok)
        unlink(tmp);
    return ok ? TGL_OK : TGL_ERR_ARG;
}

int tgl_e2e_store_exists(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0)
        return 1;
    return errno == ENOENT ? 0 : -1;
}

int tgl_e2e_store_load(const char *path, const uint8_t key[TGL_CACHE_KEY_LEN], const char *context, uint8_t **plain, size_t *n)
{
    struct stat st;
    uint8_t *box;
    size_t off = 0;
    int fd, rc;
    *plain = NULL; *n = 0;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return errno == ENOENT ? 0 : TGL_ERR_ARG;
    if (fstat(fd, &st) != 0 || st.st_size < 0) {
        close(fd);
        return TGL_ERR_ARG;
    }
    if ((uint64_t)st.st_size > TGL_E2E_FILE_MAX || st.st_size < TGL_CACHE_OVERHEAD) {
        close(fd);
        return TGL_ERR_SECURITY;
    }
    if (!(box = (uint8_t *)malloc((size_t)st.st_size))) {
        close(fd);
        return TGL_ERR_MEM;
    }
    while (off < (size_t)st.st_size) {
        ssize_t r = read(fd, box + off, (size_t)st.st_size - off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        off += (size_t)r;
    }
    close(fd);
    if (off != (size_t)st.st_size) {
        free(box);
        return TGL_ERR_ARG;
    }
    rc = tgl_cache_open(key, context, box, off, plain, n);
    free(box);
    return rc == TGL_OK ? 1 : rc;
}

void tgl_e2e_store_remove(const char *path)
{
    char tmp[PATH_CAP];
    if (!tmp_path(path, tmp))
        return;
    unlink(tmp);
    unlink(path);
    sync_dir(path);
}
