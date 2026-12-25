/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Login CLI on top of tgl_client: used for manual tests against the test DC and by the Python end-to-end tests.
 *
 *   tgl_login [--test | --prod | --host H --port P --key-file F] [--store DIR] [--schema PATH] [--no-poll] CMD
 *   CMD: login | status | logout | reset | chats [all] | history TYPE ID [PAGES] | send TYPE ID TEXT... | repl
 *   TYPE: user | group | channel. The chat commands need a finished login and use core/tgl_chats (DIALOG / MSG lines);
 *   repl reads commands from stdin (see cmd_repl) and prints DONE after each one.
 *
 * Output is line based and flushed per line (see the PROMPT / STATE / CODE / PWHINT / RPCERR / ERR / USER lines).
 * api_id / api_hash come from TGL_API_ID / TGL_API_HASH or ios/TGLApp/TGLSecrets.h; they are never printed. */
#include "tgl_book.h"
#include "tgl_cache.h"
#include "tgl_chats.h"
#include "tgl_chats_more.h"
#include "tgl_groups.h"
#include "tgl_sched.h"
#include "tgl_seen.h"
#include "tgl_crypto.h"
#include "tgl_client.h"
#include "tgl_voice.h"
#include "tgl_mp4.h"
#include "tgl_webp.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>

#define EXIT_KEY_REJECTED 3
#define EXIT_LOGGED_OUT   4

/* ---------- output ---------- */

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

/* One protocol line must stay one line: control characters become spaces. */
static const char *oneline(const char *s, char *buf, size_t cap)
{
    size_t i;
    for (i = 0; s[i] && i + 1 < cap; i++)
        buf[i] = ((unsigned char)s[i] < 0x20 || s[i] == 0x7f) ? ' ' : s[i];
    buf[i] = 0;
    return buf;
}

/* ---------- file storage ---------- */

typedef struct { char dir[1024]; } fstore;

static int name_ok(const char *name)
{
    size_t i, n = strlen(name);
    if (n == 0 || n > 64 || name[0] == '.')
        return 0;
    for (i = 0; i < n; i++) {
        char ch = name[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
              ch == '.' || ch == '_' || ch == '-'))
            return 0;
    }
    return 1;
}

static int path_of(const fstore *s, const char *name, char *out, size_t cap)
{
    if (!name_ok(name))
        return -1;
    return snprintf(out, cap, "%s/%s", s->dir, name) < (int)cap ? 0 : -1;
}

static int fs_load(void *ctx, const char *name, uint8_t *buf, size_t cap, size_t *n)
{
    char path[1200];
    int fd;
    size_t got = 0;
    char extra;
    *n = 0;
    if (path_of((const fstore *)ctx, name, path, sizeof path) != 0)
        return -1;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return errno == ENOENT ? 0 : -1;
    while (got < cap) {
        ssize_t r = read(fd, buf + got, cap - got);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        if (r == 0)
            break;
        got += (size_t)r;
    }
    if (got == cap) {                       /* a full buffer must be the whole file */
        ssize_t e;
        do e = read(fd, &extra, 1); while (e < 0 && errno == EINTR);
        if (e != 0) {
            close(fd);
            return -1;
        }
    }
    close(fd);
    *n = got;
    return 1;
}

static int fs_save(void *ctx, const char *name, const uint8_t *buf, size_t n)
{
    const fstore *s = (const fstore *)ctx;
    char path[1200], tmp[1300];
    int fd;
    size_t off = 0;
    if (path_of(s, name, path, sizeof path) != 0)
        return 0;
    if (snprintf(tmp, sizeof tmp, "%s/.%s.tmp.%ld", s->dir, name, (long)getpid()) >= (int)sizeof tmp)
        return 0;
    fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        if (errno != EEXIST)
            return 0;
        unlink(tmp);
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0)
            return 0;
    }
    while (off < n) {
        ssize_t w = write(fd, buf + off, n - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            unlink(tmp);
            return 0;
        }
        off += (size_t)w;
    }
    if (fsync(fd) != 0 || close(fd) != 0) {
        unlink(tmp);
        return 0;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return 0;
    }
    return 1;
}

static int fs_remove(void *ctx, const char *name)
{
    char path[1200];
    if (path_of((const fstore *)ctx, name, path, sizeof path) != 0)
        return 0;
    if (unlink(path) != 0 && errno != ENOENT)
        return 0;
    return 1;
}

/* mkdir -p with mode 0700, then enforce 0700 on the final directory. */
static int ensure_dir(const char *path)
{
    char tmp[1024];
    size_t i, n = strlen(path);
    struct stat st;
    if (n == 0 || n >= sizeof tmp)
        return -1;
    memcpy(tmp, path, n + 1);
    for (i = 1; i < n; i++)
        if (tmp[i] == '/') {
            tmp[i] = 0;
            if (mkdir(tmp, 0700) != 0 && errno != EEXIST)
                return -1;
            tmp[i] = '/';
        }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST)
        return -1;
    if (stat(tmp, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid())
        return -1;
    if ((st.st_mode & 0777) != 0700 && chmod(tmp, 0700) != 0)
        return -1;
    return 0;
}

/* ---------- configuration ---------- */

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Key file: line 1 n as 512 hex digits, line 2 e in decimal. */
static int load_key_file(const char *path, tgl_rsa_key *k)
{
    FILE *f = fopen(path, "r");
    char l1[1024], l2[128];
    int i;
    if (!f)
        return -1;
    if (!fgets(l1, sizeof l1, f) || !fgets(l2, sizeof l2, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    l1[strcspn(l1, "\r\n")] = 0;
    if (strlen(l1) != 512)
        return -1;
    for (i = 0; i < 256; i++) {
        int h = hexval(l1[2 * i]), l = hexval(l1[2 * i + 1]);
        if (h < 0 || l < 0)
            return -1;
        k->n[i] = (uint8_t)(h * 16 + l);
    }
    k->e = (uint32_t)strtoul(l2, NULL, 10);
    if (k->e == 0)
        return -1;
    return tgl_rsa_fingerprint(k->n, k->e, &k->fingerprint) == TGL_OK ? 0 : -1;
}

static char *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    char *b;
    long len;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (len = ftell(f)) < 0 || len > 16 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    b = (char *)malloc((size_t)len + 1);
    if (!b || fread(b, 1, (size_t)len, f) != (size_t)len) {
        free(b);
        fclose(f);
        return NULL;
    }
    fclose(f);
    b[len] = 0;
    *n = (size_t)len;
    return b;
}

/* "#define NAME value" lines of TGLSecrets.h. */
static int secrets_from_header(const char *path, int *api_id, char *hash, size_t hcap)
{
    FILE *f = fopen(path, "r");
    char line[512];
    int found = 0;
    if (!f)
        return 0;
    while (fgets(line, sizeof line, f)) {
        char *p;
        if (strncmp(line, "#define", 7) != 0)
            continue;
        p = line + 7;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "TGL_API_ID", 10) == 0 && (p[10] == ' ' || p[10] == '\t')) {
            *api_id = atoi(p + 10);
            found |= 1;
        } else if (strncmp(p, "TGL_API_HASH", 12) == 0 && (p[12] == ' ' || p[12] == '\t')) {
            char *q = strchr(p + 12, '"'), *e;
            if (q && (e = strchr(q + 1, '"')) != NULL && (size_t)(e - q - 1) < hcap) {
                memcpy(hash, q + 1, (size_t)(e - q - 1));
                hash[e - q - 1] = 0;
                found |= 2;
            }
        }
    }
    fclose(f);
    return found == 3;
}

/* ---------- input ---------- */

/* Reads one line straight from fd 0 (no stdio copy of secrets). 0 = EOF before any byte. */
static int read_line(char *buf, size_t cap, int hide)
{
    struct termios old, quiet;
    int tty = hide && isatty(0), got = 0;
    size_t n = 0;
    if (tty && tcgetattr(0, &old) == 0) {
        quiet = old;
        quiet.c_lflag &= ~(tcflag_t)ECHO;
        tcsetattr(0, TCSANOW, &quiet);
    } else {
        tty = 0;
    }
    for (;;) {
        char ch;
        ssize_t r = read(0, &ch, 1);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        got = 1;
        if (ch == '\n')
            break;
        if (n + 1 < cap)
            buf[n++] = ch;
    }
    buf[n] = 0;
    while (n > 0 && buf[n - 1] == '\r')
        buf[--n] = 0;
    if (tty) {
        tcsetattr(0, TCSANOW, &old);
        (void)!write(1, "\n", 1);
    }
    return got;
}

/* ---------- helpers ---------- */

static int exit_for(int rc)
{
    if (rc == TGL_ERR_KEY_REJECTED) return EXIT_KEY_REJECTED;
    if (rc == TGL_ERR_LOGGED_OUT) return EXIT_LOGGED_OUT;
    return 1;
}

static void report(tgl_client *c, int rc)
{
    char b[256];
    if (rc == TGL_ERR_RPC) {
        const tgl_rpc_error *e = tgl_client_last_rpc_error(c);
        say("RPCERR %d %s", e->code, oneline(e->message, b, sizeof b));
    } else {
        say("ERR %d", rc);
        if (rc == TGL_ERR_UNSUPPORTED) {
            const tgl_rpc_error *e = tgl_client_last_rpc_error(c);
            say("RPCERR 0 %s", oneline(e->message, b, sizeof b));
        }
    }
}

static const char *state_name(tgl_login_state s)
{
    switch (s) {
    case TGL_LOGIN_PHONE: return "PHONE";
    case TGL_LOGIN_CODE: return "CODE";
    case TGL_LOGIN_PASSWORD: return "PASSWORD";
    case TGL_LOGIN_SIGNUP: return "SIGNUP";
    default: return "READY";
    }
}

static void print_user(const tgl_login_info *i)
{
    char a[256], b[256], u[128], p[64];
    say("USER id=%lld first=%s last=%s username=%s phone=%s", (long long)i->user_id,
        oneline(i->first_name, a, sizeof a), oneline(i->last_name, b, sizeof b),
        oneline(i->username, u, sizeof u), oneline(i->user_phone, p, sizeof p));
}

static void print_code(const tgl_login_info *i)
{
    char h[256];
    say("CODE type=%d len=%d timeout=%d next=%d hint=%s", (int)i->code_type, i->code_length, i->resend_timeout,
        i->next_type_available ? 1 : 0, oneline(i->code_hint, h, sizeof h));
}

/* ---------- commands ---------- */

static int connect_retry(tgl_client *c)
{
    int rc = tgl_client_connect(c);
    if (rc == TGL_ERR_LOGGED_OUT)           /* state was cleared: a fresh login is possible */
        rc = tgl_client_connect(c);
    return rc;
}

static int cmd_login(tgl_client *c, int no_poll)
{
    tgl_login_state last = (tgl_login_state)-1;
    int errs = 0, announce = 1, rc;
    char line[1024], first[256];

    rc = connect_retry(c);
    if (rc != TGL_OK) {
        report(c, rc);
        return exit_for(rc);
    }
    for (;;) {
        const tgl_login_info *info = tgl_login_get(c);
        tgl_login_state st = info->state;
        if (st != last) {
            say("STATE %s dc=%d", state_name(st), tgl_client_dc(c));
            last = st;
            announce = 1;
        }
        if (announce) {
            if (st == TGL_LOGIN_CODE)
                print_code(info);
            else if (st == TGL_LOGIN_PASSWORD) {
                char h[256];
                say("PWHINT %s", oneline(info->password_hint, h, sizeof h));
            }
            announce = 0;
        }
        if (st == TGL_LOGIN_READY) {
            rc = tgl_login_refresh_self(c);
            if (rc != TGL_OK)
                report(c, rc);
            print_user(tgl_login_get(c));
            if (!no_poll)
                tgl_client_poll(c, 500);
            return 0;
        }
        switch (st) {
        case TGL_LOGIN_PHONE:
            say("PROMPT phone");
            if (!read_line(line, sizeof line, 0))
                return 1;
            rc = tgl_login_send_code(c, line);
            break;
        case TGL_LOGIN_CODE:
            say("PROMPT code");
            if (!read_line(line, sizeof line, 0))
                return 1;
            if (strcmp(line, "!resend") == 0) {
                rc = tgl_login_resend_code(c);
                announce = 1;
            } else if (strcmp(line, "!cancel") == 0) {
                rc = tgl_login_cancel(c);
            } else {
                rc = tgl_login_sign_in(c, line);
            }
            break;
        case TGL_LOGIN_PASSWORD:
            say("PROMPT password");
            if (!read_line(line, sizeof line, 1))
                return 1;
            rc = tgl_login_check_password(c, line);
            break;
        default:
            say("PROMPT signup_first");
            if (!read_line(first, sizeof first, 0))
                return 1;
            say("PROMPT signup_last");
            if (!read_line(line, sizeof line, 0))
                return 1;
            rc = tgl_login_sign_up(c, first, line);
            break;
        }
        tgl_wipe(line, sizeof line);
        if (rc == TGL_OK) {
            errs = 0;
            continue;
        }
        report(c, rc);
        if (rc == TGL_ERR_KEY_REJECTED || rc == TGL_ERR_INTERRUPTED)
            return exit_for(rc);
        if (++errs >= 5)
            return 1;
    }
}

static int cmd_status(tgl_client *c, int no_poll)
{
    int rc = tgl_client_connect(c);
    const tgl_login_info *i;
    if (rc != TGL_OK) {
        report(c, rc);
        return exit_for(rc);
    }
    i = tgl_login_get(c);
    say("STATE %s dc=%d", state_name(i->state), tgl_client_dc(c));
    if (i->state == TGL_LOGIN_READY) {
        rc = tgl_login_refresh_self(c);
        if (rc != TGL_OK) {
            report(c, rc);
            return exit_for(rc);
        }
        print_user(tgl_login_get(c));
        if (!no_poll)
            tgl_client_poll(c, 500);
    }
    return 0;
}

static void cache_delete(void);

static int cmd_logout(tgl_client *c)
{
    int rc = tgl_login_log_out(c);
    if (rc != TGL_OK) {
        report(c, rc);
        return exit_for(rc);
    }
    say("LOGGED_OUT");
    cache_delete();
    return 0;
}

static int cmd_reset(tgl_client *c)
{
    int rc = tgl_client_reset(c);
    if (rc != TGL_OK) {
        report(c, rc);
        return 1;
    }
    say("RESET");
    cache_delete();
    return 0;
}


/* ---------- encrypted chat cache (repl only) ---------- */

static tgl_chats *g_chats;

static fstore *g_fs;
static int g_test_env;
static uint8_t g_cache_key[TGL_CACHE_KEY_LEN];
static int g_have_key;
static unsigned g_saved_rev;
static const char *g_cache_state = "none";

static void cache_context(const tgl_client *c, char *out, size_t cap)
{
    snprintf(out, cap, "legacygram-cache-v1:%s:%lld", g_test_env ? "test" : "prod", (long long)tgl_login_get(c)->user_id);
}

static void cache_delete(void)
{
    if (g_fs) {
        fs_remove(g_fs, "cache.dat");
        fs_remove(g_fs, "cache.key");
    }
    tgl_wipe(g_cache_key, sizeof g_cache_key);
    g_have_key = 0;
}

/* Loads or creates the key. -1: storage failure. */
static int cache_key(int create)
{
    size_t n = 0;
    int r;
    if (g_have_key)
        return 0;
    r = fs_load(g_fs, "cache.key", g_cache_key, sizeof g_cache_key, &n);
    if (r < 0)
        return -1;
    if (r == 1 && n == sizeof g_cache_key) {
        g_have_key = 1;
        return 0;
    }
    if (!create)
        return 0;
    if (tgl_random(g_cache_key, sizeof g_cache_key) != TGL_OK || !fs_save(g_fs, "cache.key", g_cache_key, sizeof g_cache_key))
        return -1;
    g_have_key = 1;
    return 0;
}

static void cache_load(tgl_client *c)
{
    uint8_t *buf, *plain = NULL;
    size_t n = 0, pn = 0;
    char ctx[128];
    int r;
    g_cache_state = "none";
    if (!g_fs || !g_chats || tgl_login_get(c)->state != TGL_LOGIN_READY)
        return;
    buf = (uint8_t *)malloc(TGL_CACHE_MAX_BYTES + 64);
    if (!buf)
        return;
    r = fs_load(g_fs, "cache.dat", buf, TGL_CACHE_MAX_BYTES + 64, &n);
    if (r == 1) {
        if (cache_key(0) != 0 || !g_have_key) {
            g_cache_state = "bad";
        } else {
            cache_context(c, ctx, sizeof ctx);
            r = tgl_cache_open(g_cache_key, ctx, buf, n, &plain, &pn);
            if (r == TGL_OK) {
                r = tgl_chats_import(g_chats, plain, pn);
                tgl_wipe(plain, pn);
                free(plain);
            }
            g_cache_state = r == TGL_OK ? "loaded" : "bad";
        }
        if (strcmp(g_cache_state, "bad") == 0)
            cache_delete();                   /* unreadable or foreign: start empty, never half-use it */
    } else if (r < 0) {
        g_cache_state = "bad";
    }
    free(buf);
    g_saved_rev = tgl_chats_cache_rev(g_chats);
}

static void cache_save(tgl_client *c, int force)
{
    uint8_t *plain = NULL, *box = NULL;
    size_t pn = 0, bn = 0;
    char ctx[128];
    if (!g_fs || !g_chats || tgl_login_get(c)->state != TGL_LOGIN_READY)
        return;
    if (!force && tgl_chats_cache_rev(g_chats) == g_saved_rev)
        return;
    if (tgl_chats_export(g_chats, &plain, &pn) != TGL_OK)
        return;
    if (cache_key(1) == 0) {
        cache_context(c, ctx, sizeof ctx);
        if (tgl_cache_seal(g_cache_key, ctx, plain, pn, &box, &bn) == TGL_OK) {
            if (fs_save(g_fs, "cache.dat", box, bn))
                g_saved_rev = tgl_chats_cache_rev(g_chats);
            free(box);
        }
    }
    tgl_wipe(plain, pn);
    free(plain);
}


/* ---------- address book sync (repl only; the numbers in the tests are invented) ---------- */

static tgl_book *g_book;
static unsigned g_book_saved_rev;
static tgl_book_contact *g_bin;               /* the address book of the repl: filled by "bookadd" */
static char **g_bin_mem;
static size_t g_nbin;
static int64_t g_book_skew;
static const char *g_book_state = "none";

static void book_delete_file(void)
{
    if (g_fs)
        fs_remove(g_fs, "book.dat");
}

static void book_load(void)
{
    uint8_t *buf;
    size_t n = 0;
    int r;
    g_book_state = "none";
    if (!g_fs || !g_book)
        return;
    buf = (uint8_t *)malloc(TGL_BOOK_MAX_BLOB + 64);
    if (!buf)
        return;
    r = fs_load(g_fs, "book.dat", buf, TGL_BOOK_MAX_BLOB + 64, &n);
    if (r == 1) {
        if (cache_key(0) != 0 || !g_have_key || tgl_book_import_sealed(g_book, g_cache_key, buf, n) != TGL_OK) {
            g_book_state = "bad";
            book_delete_file();               /* unreadable or foreign: start empty */
        } else {
            g_book_state = "loaded";
        }
    } else if (r < 0) {
        g_book_state = "bad";
    }
    free(buf);
    g_book_saved_rev = tgl_book_rev(g_book);
}

static void book_save(tgl_client *c, int force)
{
    uint8_t *box = NULL;
    size_t bn = 0;
    if (!g_fs || !g_book || tgl_login_get(c)->state != TGL_LOGIN_READY)
        return;
    if (!force && tgl_book_rev(g_book) == g_book_saved_rev)
        return;
    if (cache_key(1) == 0 && tgl_book_export_sealed(g_book, g_cache_key, &box, &bn) == TGL_OK) {
        if (fs_save(g_fs, "book.dat", box, bn))
            g_book_saved_rev = tgl_book_rev(g_book);
        free(box);
    }
}

static void book_in_clear(void)
{
    size_t i;
    for (i = 0; i < g_nbin; i++) {
        tgl_wipe(g_bin_mem[i], strlen(g_bin_mem[i]));
        free(g_bin_mem[i]);
    }
    free(g_bin_mem); free(g_bin);
    g_bin_mem = NULL; g_bin = NULL; g_nbin = 0;
}

static int book_in_add(const char *phone, const char *first, const char *last)
{
    size_t pl = strlen(phone), fl = strlen(first), ll = strlen(last);
    char *m = (char *)malloc(pl + fl + ll + 3);
    char **nm = (char **)realloc(g_bin_mem, (g_nbin + 1) * sizeof *nm);
    tgl_book_contact *nb;
    if (nm) g_bin_mem = nm;
    nb = (tgl_book_contact *)realloc(g_bin, (g_nbin + 1) * sizeof *nb);
    if (nb) g_bin = nb;
    if (!m || !nm || !nb) {
        free(m);
        return -1;
    }
    memcpy(m, phone, pl + 1);
    memcpy(m + pl + 1, first, fl + 1);
    memcpy(m + pl + fl + 2, last, ll + 1);
    g_bin_mem[g_nbin] = m;
    g_bin[g_nbin].phone = m; g_bin[g_nbin].first = m + pl + 1; g_bin[g_nbin].last = m + pl + fl + 2;
    g_nbin++;
    return 0;
}

static void book_say_state(void)
{
    tgl_book_progress p;
    static const char *names[] = { "idle", "running", "waiting", "error" };
    tgl_book_get_progress(g_book, &p);
    say("BOOK status=%s done=%d deleting=%d dpending=%d err=%d errtext=%s wait=%lld total=%lu sent=%lu matched=%lu failed=%lu "
        "uploaded=%lu umatched=%lu rev=%u file=%s",
        names[p.status], p.done, p.deleting, p.delete_pending, p.error, p.error_text[0] ? p.error_text : "-",
        (long long)(p.resume_at ? p.resume_at - ((int64_t)time(NULL) + g_book_skew) : 0), (unsigned long)p.total,
        (unsigned long)p.sent, (unsigned long)p.matched, (unsigned long)p.failed, (unsigned long)p.uploaded,
        (unsigned long)p.uploaded_matched, tgl_book_rev(g_book), g_book_state);
}

/* Returns 1 when the command was one of ours. */
static int book_cmd(tgl_client *c, char **tok, int nt, char *rest, int *rc)
{
    if (!g_book || strncmp(tok[0], "book", 4) != 0)
        return 0;
    if (!strcmp(tok[0], "bookadd") && nt == 2) {             /* bookadd PHONE [FIRST [LAST]] */
        char *first = rest ? rest : (char *)"", *last = (char *)"";
        char *sp = strchr(first, ' ');
        if (sp) {
            *sp++ = 0;
            while (*sp == ' ') sp++;
            last = sp;
        }
        say("BOOKADD rc=%d", book_in_add(tok[1], first, last));
    } else if (!strcmp(tok[0], "bookclearin")) {
        book_in_clear();
        say("BOOKCLEARIN");
    } else if (!strcmp(tok[0], "booksync")) {
        tgl_book_info i;
        *rc = tgl_book_prepare(g_book, g_bin, g_nbin, &i);
        say("BOOKSYNC rc=%d input=%lu invalid=%lu dup=%lu cap=%lu total=%lu unchanged=%lu tosend=%lu", *rc,
            (unsigned long)i.input, (unsigned long)i.invalid, (unsigned long)i.duplicates, (unsigned long)i.over_cap,
            (unsigned long)i.total, (unsigned long)i.unchanged, (unsigned long)i.to_send);
    } else if (!strcmp(tok[0], "bookstep") || !strcmp(tok[0], "bookrun")) {
        int n = !strcmp(tok[0], "bookrun") ? 1000 : nt == 2 ? atoi(tok[1]) : 1, r = TGL_OK;
        tgl_book_progress p;
        while (n-- > 0 && r == TGL_OK) {
            r = tgl_book_step(g_book);
            book_save(c, 0);
            tgl_book_get_progress(g_book, &p);
            if (p.status != TGL_BOOK_RUNNING)
                break;
        }
        *rc = r;
        say("BOOKSTEP rc=%d", r);
        book_say_state();
    } else if (!strcmp(tok[0], "bookdel")) {
        *rc = tgl_book_delete_begin(g_book, nt == 2 && !strcmp(tok[1], "reset"));
        say("BOOKDEL rc=%d", *rc);
    } else if (!strcmp(tok[0], "bookabort")) {
        tgl_book_delete_abort(g_book);
        say("BOOKABORT");
    } else if (!strcmp(tok[0], "bookcancel")) {
        tgl_book_cancel(g_book);
        say("BOOKCANCEL");
    } else if (!strcmp(tok[0], "bookforget")) {
        say("BOOKFORGET n=%lu", (unsigned long)tgl_book_forget_unmatched(g_book));
    } else if (!strcmp(tok[0], "booktime") && nt == 2) {      /* skip waits without sleeping */
        g_book_skew = atoll(tok[1]);
        tgl_book_test_skew(g_book_skew);
        say("BOOKTIME");
    } else if (!strcmp(tok[0], "bookwipe")) {                  /* forget the saved state (file included) */
        tgl_book_clear(g_book);
        book_delete_file();
        g_book_saved_rev = tgl_book_rev(g_book);
        say("BOOKWIPE");
    } else if (!strcmp(tok[0], "booksave")) {
        book_save(c, 1);
        say("BOOKSAVE");
    } else if (!strcmp(tok[0], "bookstate")) {
        book_say_state();
    } else {
        return 0;
    }
    return 1;
}

/* ---------- chats ---------- */

void tgl_chats_set_timeout_ms(tgl_chats *s, int ms);       /* tests only: not in the public header */
void tgl_chats_set_upload_big(tgl_chats *s, size_t n);     /* tests only */

static void on_update(void *ctx, const tgl_value *u)
{
    (void)ctx;
    if (g_chats)
        tgl_chats_on_update(g_chats, u);
}

static const char *ptype_name(tgl_peer_type t)
{
    return t == TGL_PEER_USER ? "user" : t == TGL_PEER_GROUP ? "group" : t == TGL_PEER_CHANNEL ? "channel" : "none";
}

static int parse_peer(const char *t, const char *id, tgl_peer *p)
{
    char *end;
    long long v;
    if (!t || !id)
        return 0;
    if (!strcmp(t, "user")) p->type = TGL_PEER_USER;
    else if (!strcmp(t, "group")) p->type = TGL_PEER_GROUP;
    else if (!strcmp(t, "channel")) p->type = TGL_PEER_CHANNEL;
    else return 0;
    v = strtoll(id, &end, 10);
    if (*end || v <= 0)
        return 0;
    p->id = v;
    return 1;
}

static void print_dialog(size_t i, const tgl_dialog_view *d)
{
    char t[600], x[8300], n[600];
    say("DIALOG %lu peer=%s:%lld archived=%d unread=%d mark=%d pinned=%d muted=%d write=%d self=%d deleted=%d bot=%d broadcast=%d "
        "verified=%d mentions=%d rxun=%d members=%d last=%d last_id=%d last_out=%d last_read=%d last_kind=%d last_svc=%d status=%d was=%d photo=%lld\ttitle=%s\ttext=%s\tfrom=%s",
        (unsigned long)i, ptype_name(d->peer.type), (long long)d->peer.id, d->archived, d->unread, d->unread_mark, d->pinned, d->muted,
        d->can_write, d->is_self, d->is_deleted, d->is_bot, d->is_broadcast, d->verified, d->mentions, d->reactions_unread, d->members, d->has_last,
        d->has_last ? d->last.id : 0, d->has_last ? d->last.out : 0, d->has_last ? d->last.read : 0,
        d->has_last ? (int)d->last.kind : 0, d->has_last ? (int)d->last.service : 0, (int)d->status, d->was_online,
        (long long)d->photo_id, oneline(d->title, t, sizeof t),
        oneline(d->has_last ? d->last.text : "", x, sizeof x), oneline(d->has_last ? d->last.from_name : "", n, sizeof n));
}

static void print_uview(const tgl_user_view *u)
{
    char a[300], b[300], un[100], ph[60];
    say("USER id=%lld contact=%d mutual=%d bot=%d deleted=%d self=%d status=%d was=%d photo=%lld\tfirst=%s\tlast=%s\tusername=%s\tphone=%s",
        (long long)u->peer.id, u->is_contact, u->is_mutual, u->is_bot, u->is_deleted, u->is_self, (int)u->status, u->was_online,
        (long long)u->photo_id, oneline(u->first_name, a, sizeof a), oneline(u->last_name, b, sizeof b), oneline(u->username, un, sizeof un),
        oneline(u->phone, ph, sizeof ph));
}

static void print_dialogs(tgl_chats *s)
{
    size_t i, n = tgl_chats_dialog_count(s);
    tgl_dialog_view d;
    say("COUNT %lu loaded=%d complete=%d", (unsigned long)n, tgl_chats_dialogs_loaded(s), tgl_chats_dialogs_complete(s));
    for (i = 0; i < n; i++)
        if (tgl_chats_dialog_at(s, i, &d))
            print_dialog(i, &d);
}

#include "rich_cmds.h"
#include "bot_cmds.h"
#include "poll_cmds.h"
#include "thread_cmds.h"

static void print_messages(tgl_chats *s)
{
    size_t i, n = tgl_chats_message_count(s);
    tgl_message_view m;
    tgl_peer o = tgl_chats_opened(s);
    say("MSGS %lu peer=%s:%lld loaded=%d complete=%d", (unsigned long)n, ptype_name(o.type), (long long)o.id,
        tgl_chats_history_loaded(s), tgl_chats_history_complete(s));
    for (i = 0; i < n; i++) {
        char x[8300], nm[600], md[600], sa[600], ss[100];
        if (!tgl_chats_message_at(s, i, &m))
            continue;
        char fw[600], rc_[4000];
        say("MSG %lu id=%d local=%lld date=%d out=%d read=%d edited=%d state=%d kind=%d svc=%d len=%lu photo=%d pid=%lld pw=%d ph=%d thumb=%lu from=%lld\tname=%s\ttext=%s\tmedia=%s\tsarg=%s"
            "\tedate=%d\tfwd=%d\tfwdname=%s\tent=%d\tcan_copy=%d\tcan_edit=%d\tcan_dm=%d\tcan_da=%d\tda_only=%d\tcan_fwd=%d"
            "\tvoice=%d\tvdur=%d\tvsize=%d\tvwave=%lu\tvunread=%d\tppend=%d"
            "\tvideo=%d\tviddur=%d\tvidsize=%d\tvidw=%d\tvidh=%d\tvidmime=%d\tvidthumb=%lu\tvidthumbdl=%d"
            "\timg=%d\timgkind=%d\timgdl=%d\timgw=%d\timgh=%d\timgsize=%d\timgthumb=%lu\timgthumbdl=%d\tstk=%d\tstkkind=%d\tstkdl=%d\tstkw=%d\tstkh=%d\tstkmask=%d\tstkthumb=%lu\tstkthumbdl=%d\tstkset=%s\treplyto=%d\tcan_reply=%d\tgif=%d\tttl=%d\texpired=%d%s",
            (unsigned long)i, m.id, (long long)m.local_id, m.date, m.out, m.read, m.edited, (int)m.send_state, (int)m.kind,
            (int)m.service, (unsigned long)strlen(m.text), m.has_photo, (long long)m.photo_id, m.photo_w, m.photo_h,
            (unsigned long)m.photo_thumb_len, (long long)m.from_id, oneline(m.from_name, nm, sizeof nm), oneline(m.text, x, sizeof x),
            oneline(m.media_name, md, sizeof md), oneline(m.service_arg, sa, sizeof sa), m.edit_date, m.forwarded,
            oneline(m.fwd_name, fw, sizeof fw), m.has_entities || m.fmt != NULL, m.rights.can_copy, m.rights.can_edit, m.rights.can_delete_me,
            m.rights.can_delete_all, m.rights.delete_for_all_only, m.rights.can_forward, m.has_voice, m.voice_duration, m.voice_size,
            (unsigned long)m.voice_wave_len, m.voice_unread, m.photo_pending, m.has_video, m.video_duration, m.video_size,
            m.video_w, m.video_h, m.video_mime, (unsigned long)m.video_thumb_len, m.video_thumb_dl, m.has_image, m.image_kind,
            m.image_download, m.image_w, m.image_h, m.image_size, (unsigned long)m.image_thumb_len, m.image_thumb_dl, m.has_sticker, m.sticker_kind,
            m.sticker_download, m.sticker_w, m.sticker_h, m.sticker_mask, (unsigned long)m.sticker_thumb_len, m.sticker_thumb_dl,
            oneline(m.sticker_set, ss, sizeof ss), m.reply_to_id, m.rights.can_reply, m.has_gif, m.ttl, m.expired, rich_columns(&m, rc_, sizeof rc_));
    }
}

/* Connects and builds the store; 0 on success (prints the error otherwise). */
static int chat_setup(tgl_client *c, int *exit_code)
{
    int rc = connect_retry(c);
    if (rc != TGL_OK) {
        report(c, rc);
        *exit_code = exit_for(rc);
        return -1;
    }
    if (tgl_login_get(c)->state != TGL_LOGIN_READY) {
        say("ERR notready");
        *exit_code = 1;
        return -1;
    }
    g_chats = tgl_chats_new(c);
    if (g_chats && getenv("TGL_VIDEO_DEV"))                      /* 0 3GS, 1 A4, 2 A5: the video version picked */
        tgl_chats_set_video_device(g_chats, (tgl_vdev)atoi(getenv("TGL_VIDEO_DEV")));
    if (g_chats && getenv("TGL_CHATS_TIMEOUT_MS"))
        tgl_chats_set_timeout_ms(g_chats, atoi(getenv("TGL_CHATS_TIMEOUT_MS")));
    if (!g_chats) {
        say("ERR %d", TGL_ERR_MEM);
        *exit_code = 1;
        return -1;
    }
    return 0;
}

/* repl: no connection yet, so that a cached view works while the server is unreachable. */
static int chat_setup_offline(tgl_client *c, int *exit_code)
{
    int rc = tgl_client_restore(c);
    if (rc != TGL_OK) {
        report(c, rc);
        *exit_code = exit_for(rc);
        return -1;
    }
    if (tgl_login_get(c)->state != TGL_LOGIN_READY) {
        say("ERR notready");
        *exit_code = 1;
        return -1;
    }
    g_chats = tgl_chats_new(c);
    if (g_chats && getenv("TGL_VIDEO_DEV"))                      /* 0 3GS, 1 A4, 2 A5: the video version picked */
        tgl_chats_set_video_device(g_chats, (tgl_vdev)atoi(getenv("TGL_VIDEO_DEV")));
    if (!g_chats) {
        say("ERR %d", TGL_ERR_MEM);
        *exit_code = 1;
        return -1;
    }
    if (getenv("TGL_CHATS_TIMEOUT_MS"))
        tgl_chats_set_timeout_ms(g_chats, atoi(getenv("TGL_CHATS_TIMEOUT_MS")));
    cache_load(c);
    g_book = tgl_book_new(g_chats);
    book_load();                               /* loading never sends anything */
    return 0;
}

static void print_uview(const tgl_user_view *u);

static int chat_fail(tgl_client *c, int rc)
{
    report(c, rc);
    return exit_for(rc);
}

/* Opens `p`, loading dialog pages until it is known. */
static int open_peer(tgl_client *c, tgl_peer p, int *code)
{
    int rc = tgl_chats_sync(g_chats);
    if (rc != TGL_OK) { *code = chat_fail(c, rc); return -1; }
    for (;;) {
        rc = tgl_chats_open(g_chats, p);
        if (rc == TGL_OK)
            return 0;
        if (tgl_chats_dialogs_loaded(g_chats) && tgl_chats_dialogs_complete(g_chats)) {
            say("ERR %d", rc);
            *code = 1;
            return -1;
        }
        rc = tgl_chats_load_more_dialogs(g_chats);
        if (rc != TGL_OK) { *code = chat_fail(c, rc); return -1; }
    }
}

static int cmd_chats(tgl_client *c, int all)
{
    int rc = tgl_chats_sync(g_chats);
    if (rc == TGL_OK)
        rc = tgl_chats_load_more_dialogs(g_chats);
    while (rc == TGL_OK && all && !tgl_chats_dialogs_complete(g_chats))
        rc = tgl_chats_load_more_dialogs(g_chats);
    if (rc != TGL_OK)
        return chat_fail(c, rc);
    print_dialogs(g_chats);
    return 0;
}

static int cmd_history(tgl_client *c, tgl_peer p, int pages)
{
    int code = 0, rc, i;
    if (open_peer(c, p, &code) != 0)
        return code;
    rc = tgl_chats_load_older(g_chats);
    for (i = 1; rc == TGL_OK && i < pages && !tgl_chats_history_complete(g_chats); i++)
        rc = tgl_chats_load_older(g_chats);
    if (rc != TGL_OK)
        return chat_fail(c, rc);
    print_messages(g_chats);
    return 0;
}

static int cmd_send(tgl_client *c, tgl_peer p, const char *text)
{
    int code = 0, rc;
    int64_t id;
    if (open_peer(c, p, &code) != 0)
        return code;
    rc = tgl_chats_load_older(g_chats);
    if (rc != TGL_OK)
        return chat_fail(c, rc);
    id = tgl_chats_send_begin(g_chats, text);
    if (id < 0) {
        say("ERR %d", (int)id);
        return 1;
    }
    rc = tgl_chats_send_perform(g_chats, id);
    say("SEND local=%lld rc=%d", (long long)id, rc);
    if (rc != TGL_OK)
        report(c, rc);
    print_messages(g_chats);
    return rc == TGL_OK ? 0 : exit_for(rc);
}

/* One repl command; returns -1 to stop. Output ends with a DONE line. */
/* ---- media commands (tests): photo/avatar download to a file, and the async queue ---- */
static tgl_media *g_media;
static struct { int64_t id; char path[256]; } g_mreq[32];

static tgl_media *media_get(tgl_client *c)
{
    if (!g_media)
        g_media = tgl_media_new(c, g_chats);
    return g_media;
}

static void mreq_set(int64_t id, const char *path)
{
    size_t i;
    for (i = 0; i < sizeof g_mreq / sizeof g_mreq[0]; i++)
        if (g_mreq[i].id == 0) {
            g_mreq[i].id = id;
            snprintf(g_mreq[i].path, sizeof g_mreq[i].path, "%s", path);
            return;
        }
}

static void mresult(const tgl_media_result *r)
{
    size_t i;
    const char *path = NULL;
    for (i = 0; i < sizeof g_mreq / sizeof g_mreq[0]; i++)
        if (g_mreq[i].id == r->id) {
            path = g_mreq[i].path;
            g_mreq[i].id = 0;
        }
    if (r->result == TGL_OK && path && r->data) {        /* no data: a "doc" request, already in its file */
        FILE *f = fopen(path, "wb");
        if (f) {
            fwrite(r->data, 1, r->len, f);
            fclose(f);
        }
    }
    say("RESULT id=%lld result=%d bytes=%lu detail=%s", (long long)r->id, r->result, (unsigned long)(r->result == TGL_OK ? r->len : 0),
        r->result == TGL_OK ? "" : r->detail);
}

/* Steps until nothing is pending or a connection-level error comes back. */
static int media_run(tgl_media *m, int max_steps)
{
    int rc = 0, i;
    for (i = 0; i < max_steps && tgl_media_pending(m) > 0; i++) {
        tgl_media_result r;
        int ms;
        rc = tgl_media_step(m, &r);
        if (rc == 1) {
            mresult(&r);
            free(r.data);
            rc = 0;
        } else if (rc < 0) {
            say("STEP rc=%d", rc);
            return rc;
        }
        ms = tgl_media_next_ms(m);
        if (ms > 0) {
            struct timespec ts;
            ts.tv_sec = ms / 1000; ts.tv_nsec = (long)(ms % 1000) * 1000000L;
            nanosleep(&ts, NULL);
        }
    }
    return rc;
}

struct intr_arg { tgl_client *c; int ms; };
static void *intr_thread(void *p)
{
    struct intr_arg *a = (struct intr_arg *)p;
    struct timespec ts;
    ts.tv_sec = a->ms / 1000; ts.tv_nsec = (long)(a->ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
    tgl_client_interrupt(a->c);
    return NULL;
}

/* One shared list (cat >= 0), or the totals of all of them. */
static void print_shared(tgl_chats *s, tgl_peer p, int cat)
{
    tgl_shared_state st;
    tgl_shared_item it;
    tgl_message_view v;
    size_t i;
    if (cat < 0) {
        int c;
        for (c = 0; c < TGL_SHARED_CATS; c++) {
            int open = tgl_chats_shared_state(s, p, c, &st);          /* before st is read */
            say("SHTOTAL cat=%d open=%d total=%d", c, open, st.total);
        }
        return;
    }
    {
        int open = tgl_chats_shared_state(s, p, cat, &st);
        say("SHSTATE open=%d total=%d loaded=%d complete=%d count=%lu", open, st.total, st.loaded, st.complete, (unsigned long)st.count);
    }
    for (i = 0; tgl_chats_shared_at(s, p, cat, i, &it); i++) {
        char t[600], n[600], u[1200], f[300];
        size_t at = 0;
        if (!tgl_chats_message_at(s, it.index, &v))
            continue;
        say("SH idx=%lu id=%d kind=%d out=%d size=%lld dur=%d photo=%d video=%d voice=%d image=%d found=%d\tname=%s\tinfo=%s\ttext=%s\tfrom=%s",
            (unsigned long)it.index, v.id, (int)v.kind, v.out, (long long)it.size, it.duration, v.has_photo, v.has_video, v.has_voice,
            v.has_image, tgl_chats_shared_index(s, p, v.id, &at), oneline(it.name, n, sizeof n), oneline(it.info, u, sizeof u),
            oneline(v.text, t, sizeof t), oneline(v.from_name, f, sizeof f));
    }
}

/* Returns 1 when `line` was a media command (the answer is complete), 0 otherwise. */
static int media_cmd(tgl_client *c, const char *line)
{
    char cmd[16], a[32], b[32], path[256];
    int i1 = 0, i2 = 0, i3 = 0, prio = 0, n, rc = 0, w = 0, h = 0, async;
    long long id;
    tgl_media *m;
    tgl_media_ref ref;
    if (sscanf(line, "%15s", cmd) != 1)
        return 0;
    if (strcmp(cmd, "photo") && strcmp(cmd, "avatar") && strcmp(cmd, "mphoto") && strcmp(cmd, "mavatar") &&
        strcmp(cmd, "mstep") && strcmp(cmd, "mrun") && strcmp(cmd, "mcancel") && strcmp(cmd, "mprio") &&
        strcmp(cmd, "mclose") && strcmp(cmd, "mstate") && strcmp(cmd, "thumb") && strcmp(cmd, "midle") &&
        strcmp(cmd, "mintr") && strcmp(cmd, "voice") && strcmp(cmd, "mvoice") && strcmp(cmd, "video") &&
        strcmp(cmd, "mvideo") && strcmp(cmd, "vthumb") && strcmp(cmd, "mvthumb") && strcmp(cmd, "mprog") &&
        strcmp(cmd, "sticker") && strcmp(cmd, "msticker") && strcmp(cmd, "sthumb") && strcmp(cmd, "msthumb") &&
        strcmp(cmd, "image") && strcmp(cmd, "mimage") && strcmp(cmd, "ithumb") && strcmp(cmd, "mithumb") &&
        strcmp(cmd, "doc") && strcmp(cmd, "mdoc") && strcmp(cmd, "secret"))
        return 0;
    if (!strcmp(cmd, "thumb")) {                         /* thumb IDX FILE: the stripped thumbnail as a JPEG file */
        tgl_message_view v;
        uint8_t *j = NULL;
        size_t jn = 0;
        if (sscanf(line, "%*s %d %255s", &i1, path) == 2 && tgl_chats_message_at(g_chats, (size_t)i1, &v)) {
            rc = tgl_photo_thumb_jpeg(&v, &j, &jn);
            if (rc == TGL_OK) {
                FILE *f = fopen(path, "wb");
                if (f) { fwrite(j, 1, jn, f); fclose(f); }
            }
            free(j);
        } else {
            rc = TGL_ERR_ARG;
        }
        say("THUMB rc=%d bytes=%lu", rc, (unsigned long)jn);
        say("DONE");
        return 1;
    }
    m = media_get(c);
    if (!m) {
        say("MEDIA rc=%d", TGL_ERR_MEM);
        return 1;
    }
    async = cmd[0] == 'm';
    if ((!strcmp(cmd, "photo") || !strcmp(cmd, "mphoto")) &&
        (n = sscanf(line, "%*s %d %d %d %255s %d", &i1, &i2, &i3, path, &prio)) >= 4) {
        rc = tgl_chats_message_photo(g_chats, (size_t)i1, i2, i3, &ref, &w, &h);
        if (rc != TGL_OK) {
            say("PHOTO rc=%d", rc);
        } else {
            int64_t r = tgl_media_request(m, &ref, prio);
            say("REQ id=%lld w=%d h=%d type=%s", (long long)r, w, h, ref.thumb_type);
            if (r > 0) {
                mreq_set(r, path);
                if (!async)
                    media_run(m, 100000);
            }
        }
    } else if (!strcmp(cmd, "secret") && sscanf(line, "%*s %d %255s", &i1, path) == 2) {   /* secret MSGID FILE: fetch and download */
        tgl_secret_info si;
        rc = tgl_chats_secret_fetch(g_chats, tgl_chats_opened(g_chats), i1, &ref, &si);
        say("SECRET rc=%d expired=%d kind=%d ttl=%d dur=%d w=%d", rc, si.expired, si.kind, si.ttl, si.duration, si.w);
        if (rc == TGL_OK) {
            int64_t r = tgl_media_request(m, &ref, 2);
            say("REQ id=%lld", (long long)r);
            if (r > 0) {
                mreq_set(r, path);
                media_run(m, 100000);
            }
        }
    } else if ((!strcmp(cmd, "voice") || !strcmp(cmd, "mvoice")) && (n = sscanf(line, "%*s %d %255s %d", &i1, path, &prio)) >= 2) {
        rc = tgl_chats_message_voice(g_chats, (size_t)i1, &ref);
        if (rc != TGL_OK) {
            say("VOICE rc=%d", rc);
        } else {
            int64_t r = tgl_media_request(m, &ref, n >= 3 ? prio : 1);
            say("REQ id=%lld", (long long)r);
            if (r > 0) {
                mreq_set(r, path);
                if (!async)
                    media_run(m, 100000);
            }
        }
    } else if ((!strcmp(cmd, "video") || !strcmp(cmd, "mvideo") || !strcmp(cmd, "vthumb") || !strcmp(cmd, "mvthumb")) &&
               (n = sscanf(line, "%*s %d %255s %d", &i1, path, &prio)) >= 2) {
        int thumb = cmd[0] == 'v' ? cmd[1] == 't' : cmd[2] == 't';
        rc = thumb ? tgl_chats_message_video_thumb(g_chats, (size_t)i1, &ref) : tgl_chats_message_video(g_chats, (size_t)i1, &ref);
        if (rc != TGL_OK) {
            say("VIDEO rc=%d", rc);
        } else {
            int64_t r = tgl_media_request(m, &ref, n >= 3 ? prio : 1);
            say("REQ id=%lld", (long long)r);
            if (r > 0) {
                mreq_set(r, path);
                if (!async)
                    media_run(m, 100000);
            }
        }
    } else if ((!strcmp(cmd, "image") || !strcmp(cmd, "mimage") || !strcmp(cmd, "ithumb") || !strcmp(cmd, "mithumb")) &&
               (n = sscanf(line, "%*s %d %255s %d", &i1, path, &prio)) >= 2) {
        int thumb = cmd[0] == 'i' ? cmd[1] == 't' : cmd[1] == 'i' && cmd[2] == 't';
        rc = thumb ? tgl_chats_message_image_thumb(g_chats, (size_t)i1, &ref) : tgl_chats_message_image(g_chats, (size_t)i1, &ref);
        if (rc != TGL_OK) {
            say("IMAGE rc=%d", rc);
        } else {
            int64_t r = tgl_media_request(m, &ref, n >= 3 ? prio : 1);
            say("REQ id=%lld", (long long)r);
            if (r > 0) {
                mreq_set(r, path);
                if (!async)
                    media_run(m, 100000);
            }
        }
    } else if ((!strcmp(cmd, "doc") || !strcmp(cmd, "mdoc")) && (n = sscanf(line, "%*s %d %255s", &i1, path)) == 2) {
        rc = tgl_chats_message_file(g_chats, (size_t)i1, &ref);         /* any file, written to disk as it arrives */
        if (rc != TGL_OK) {
            say("FILE rc=%d", rc);
        } else {
            int64_t r = tgl_media_request_file(m, &ref, 1, path);
            say("REQ id=%lld", (long long)r);
            if (r > 0) {
                mreq_set(r, path);
                if (!async)
                    media_run(m, 100000);
            }
        }
    } else if ((!strcmp(cmd, "sticker") || !strcmp(cmd, "msticker") || !strcmp(cmd, "sthumb") || !strcmp(cmd, "msthumb")) &&
               (n = sscanf(line, "%*s %d %255s %d", &i1, path, &prio)) >= 2) {
        int thumb = cmd[0] == 's' ? cmd[1] == 't' && cmd[2] == 'h' : cmd[2] == 't' && cmd[3] == 'h';
        rc = thumb ? tgl_chats_message_sticker_thumb(g_chats, (size_t)i1, &ref) : tgl_chats_message_sticker(g_chats, (size_t)i1, &ref);
        if (rc != TGL_OK) {
            say("STICKER rc=%d", rc);
        } else {
            int64_t r = tgl_media_request(m, &ref, n >= 3 ? prio : 1);
            say("REQ id=%lld", (long long)r);
            if (r > 0) {
                mreq_set(r, path);
                if (!async)
                    media_run(m, 100000);
            }
        }
    } else if ((!strcmp(cmd, "avatar") || !strcmp(cmd, "mavatar")) &&
               (n = sscanf(line, "%*s %31s %31s %d %255s %d", a, b, &i1, path, &prio)) >= 4) {
        tgl_peer pr;
        if (!parse_peer(a, b, &pr)) {
            say("AVATAR rc=%d", TGL_ERR_ARG);
        } else if ((rc = tgl_chats_avatar_ref(g_chats, pr, i1, &ref)) != TGL_OK) {
            say("AVATAR rc=%d", rc);
        } else {
            int64_t r = tgl_media_request(m, &ref, prio);
            say("REQ id=%lld", (long long)r);
            if (r > 0) {
                mreq_set(r, path);
                if (!async)
                    media_run(m, 100000);
            }
        }
    } else if (!strcmp(cmd, "mstep") || !strcmp(cmd, "mrun")) {
        n = sscanf(line, "%*s %d", &i1);
        rc = media_run(m, !strcmp(cmd, "mrun") ? 100000 : n == 1 ? i1 : 1);
        say("MRUN rc=%d pending=%d", rc, tgl_media_pending(m));
    } else if (!strcmp(cmd, "mcancel") && sscanf(line, "%*s %lld", &id) == 1) {
        say("MCANCEL ok=%d", tgl_media_cancel(m, id));
    } else if (!strcmp(cmd, "mprio") && sscanf(line, "%*s %lld %d", &id, &i1) == 2) {
        say("MPRIO ok=%d", tgl_media_prioritize(m, id, i1));
    } else if (!strcmp(cmd, "mclose")) {
        tgl_media_close_connection(m);
        say("MCLOSE");
    } else if (!strcmp(cmd, "mprog") && sscanf(line, "%*s %lld", &id) == 1) {
        size_t got = 0, total = 0;
        int pend = tgl_media_progress(m, id, &got, &total);
        say("MPROG pending=%d got=%lu total=%lu", pend, (unsigned long)got, (unsigned long)total);
    } else if (!strcmp(cmd, "mstate")) {
        int nx = tgl_media_next_ms(m);
        say("MSTATE pending=%d next_ms=%d conn=%d", tgl_media_pending(m), nx, tgl_media_connected(m));
    } else if (!strcmp(cmd, "midle") && sscanf(line, "%*s %d", &i1) == 1) {
        tgl_media_set_idle_ms(m, i1);
        say("MIDLE");
    } else if (!strcmp(cmd, "mintr") && sscanf(line, "%*s %d", &i1) == 1) {
        /* tgl_client_interrupt from another thread after i1 ms while stepping: how fast does the step come back? */
        struct intr_arg ia;
        pthread_t th;
        struct timespec t0, t1;
        ia.c = c; ia.ms = i1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        pthread_create(&th, NULL, intr_thread, &ia);
        rc = media_run(m, 1);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        pthread_join(th, NULL);
        say("MINTR rc=%d ms=%ld pending=%d", rc, (long)((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000),
            tgl_media_pending(m));
        tgl_media_close_connection(m);
        tgl_client_clear_interrupt(c);
    } else {
        say("UNKNOWN");
    }
    if (rc == TGL_ERR_LOGGED_OUT) {
        say("LOGGED_OUT");
        tgl_book_clear(g_book);
        book_delete_file();
        g_book_saved_rev = tgl_book_rev(g_book);
        cache_delete();
    }
    cache_save(c, 0);
    book_save(c, 0);
    say("DONE");
    return 1;
}

/* ---- sticker library commands (tests): "stk SUB [ARGS]" ---- */
static tgl_stickers *g_stk;
static tgl_sticker_set_view g_resolved;

static void stk_print_docs(const char *tag, tgl_stk_source src, int64_t set_id)
{
    tgl_sticker_doc d;
    size_t i;
    for (i = 0; tgl_stickers_at(g_stk, src, set_id, i, &d); i++)
        say("%s i=%lu id=%lld kind=%d set=%lld thumb=%d\talt=%s", tag, (unsigned long)i, (long long)d.id, d.kind,
            (long long)d.set_id, d.thumb_type[0] != 0, d.alt);
}

static void stk_print(void)
{
    tgl_sticker_set_view v;
    size_t i;
    say("STKLIST loaded=%d sets=%lu recent=%lu faved=%lu", tgl_stickers_sets_loaded(g_stk), (unsigned long)tgl_stickers_set_count(g_stk),
        (unsigned long)tgl_stickers_count(g_stk, TGL_STK_RECENT, 0), (unsigned long)tgl_stickers_count(g_stk, TGL_STK_FAVED, 0));
    for (i = 0; tgl_stickers_set_at(g_stk, i, &v); i++)
        say("STKSET id=%lld count=%d loaded=%d thumb=%d cover=%lld\ttitle=%s", (long long)v.id, v.count, v.loaded, v.has_thumb,
            (long long)v.cover_id, v.title);
    stk_print_docs("STKRECENT", TGL_STK_RECENT, 0);
    stk_print_docs("STKFAVED", TGL_STK_FAVED, 0);
}

static void stk_cmd(tgl_client *c, const char *sub, const char *args)
{
    long long a = 0, b = 0, d = 0;
    char path[256];
    int rc = TGL_OK;
    if (!g_stk)
        g_stk = tgl_stickers_new(g_chats);
    if (!strcmp(sub, "sets")) rc = tgl_stickers_load_sets(g_stk);
    else if (!strcmp(sub, "recent")) rc = tgl_stickers_load_recent(g_stk);
    else if (!strcmp(sub, "faved")) rc = tgl_stickers_load_faved(g_stk);
    else if (!strcmp(sub, "set") && sscanf(args, "%lld", &a) == 1) {
        rc = tgl_stickers_load_set(g_stk, a);
        stk_print_docs("STKDOC", TGL_STK_SET, a);
    } else if (!strcmp(sub, "list")) {
        stk_print();
    } else if (!strcmp(sub, "send") || !strcmp(sub, "begin")) {          /* stk send|begin DOCID [REPLYTO] */
        tgl_sticker_doc doc;
        int64_t id;
        if (sscanf(args, "%lld %lld", &a, &b) < 1 || !tgl_stickers_find(g_stk, a, &doc)) {
            rc = TGL_ERR_ARG;
        } else {
            id = tgl_chats_send_sticker_begin(g_chats, &doc);
            if (id > 0 && b > 0) (void)tgl_chats_send_set_reply(g_chats, id, (int)b);
            rc = id < 0 ? (int)id : !strcmp(sub, "send") ? tgl_chats_send_perform(g_chats, id) : TGL_OK;
            say("STKSEND local=%lld", (long long)id);
        }
    } else if (!strcmp(sub, "resolve") && sscanf(args, "%lld", &a) == 1) {   /* the set of message row a */
        tgl_sticker_doc doc;
        memset(&g_resolved, 0, sizeof g_resolved);
        rc = tgl_chats_message_sticker_doc(g_chats, (size_t)a, &doc);
        if (rc == TGL_OK) rc = tgl_stickers_resolve(g_stk, &doc, &g_resolved);
        if (rc == TGL_OK) say("STKRESOLVE installed=%d count=%d id=%lld\ttitle=%s", g_resolved.installed, g_resolved.count,
                              (long long)g_resolved.id, g_resolved.title);
    } else if (!strcmp(sub, "install")) {
        rc = tgl_stickers_install(g_stk, g_resolved.id, g_resolved.access_hash);
    } else if (!strcmp(sub, "dl") && sscanf(args, "%lld %lld %255s", &a, &d, path) == 3) {   /* DOCID THUMB FILE; DOCID 0: set icon of THUMB */
        tgl_media_ref ref;
        tgl_media *m = media_get(c);
        rc = a ? tgl_stickers_ref(g_stk, a, (int)d, &ref) : tgl_stickers_set_thumb_ref(g_stk, d, &ref);
        if (rc == TGL_OK && m) {
            int64_t r = tgl_media_request(m, &ref, 1);
            say("REQ id=%lld", (long long)r);
            if (r > 0) { mreq_set(r, path); media_run(m, 100000); }
        }
    } else if ((!strcmp(sub, "save") || !strcmp(sub, "load")) && sscanf(args, "%255s", path) == 1) {
        if (sub[0] == 's') {
            uint8_t *p = NULL;
            size_t n = 0;
            FILE *f;
            rc = tgl_stickers_export(g_stk, &p, &n);
            if (rc == TGL_OK && (f = fopen(path, "wb")) != NULL) { fwrite(p, 1, n, f); fclose(f); }
            free(p);
        } else {
            size_t n = 0;
            char *p = read_file(path, &n);
            rc = p ? tgl_stickers_import(g_stk, (const uint8_t *)p, n) : TGL_ERR_ARG;
            free(p);
        }
    } else {
        rc = TGL_ERR_ARG;
    }
    say("STK rc=%d", rc);
    if (rc != TGL_OK)
        report(c, rc);
}

#include "gif_cmds.h"

/* Chat list extras (core/tgl_chats_more.h). 1: the command was one of them. */
static int more_cmd(tgl_client *c, char **tok, int nt, const char *rest, int *rc)
{
    tgl_peer pr;
    (void)c; (void)rest;
    if (!strcmp(tok[0], "typing") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {           /* typing TYPE ID */
        tgl_typing_view v;
        if (tgl_chats_typing(g_chats, pr, &v))
            say("TYPING count=%d action=%d\tname=%s", v.count, v.action, v.name);
        else
            say("TYPING count=0");
    } else if (!strcmp(tok[0], "setdraft") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) { /* setdraft TYPE ID REPLY [TEXT] */
        const char *t = strchr(rest, ' ');
        *rc = tgl_chats_set_draft(g_chats, pr, t ? t + 1 : "", atoi(rest));
        say("SETDRAFT rc=%d", *rc);
    } else if (!strcmp(tok[0], "draft") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {      /* draft TYPE ID */
        tgl_draft_view v;
        if (tgl_chats_draft(g_chats, pr, &v))
            say("DRAFT has=1 reply=%d unsynced=%d\ttext=%s", v.reply_id, v.unsynced, v.text);
        else
            say("DRAFT has=0");
    } else if (!strcmp(tok[0], "pin") && nt == 3 && rest && parse_peer(tok[1], tok[2], &pr)) { /* pin TYPE ID 0|1 */
        *rc = tgl_chats_set_pinned(g_chats, pr, atoi(rest));
        say("PIN rc=%d limit=%d", *rc, tgl_chats_pin_limit(g_chats, 0));
    } else if (!strcmp(tok[0], "setunread") && nt == 3 && rest && parse_peer(tok[1], tok[2], &pr)) { /* setunread TYPE ID 0|1 */
        *rc = tgl_chats_set_unread(g_chats, pr, atoi(rest));
        say("UNREAD rc=%d", *rc);
    } else if (!strcmp(tok[0], "pins") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {      /* pins TYPE ID (of the open chat) */
        size_t i, n = tgl_chats_pin_count(g_chats, pr);
        char ids[1024] = "";
        for (i = 0; i < n; i++) {
            tgl_pin_view v;
            if (tgl_chats_pin_at(g_chats, pr, i, &v))
                snprintf(ids + strlen(ids), sizeof ids - strlen(ids), "%s%d", i ? "," : "", v.id);
        }
        say("PINS n=%lu hidden=%d can=%d ids=%s", (unsigned long)n, tgl_chats_pins_hidden(g_chats, pr), tgl_chats_can_pin(g_chats, pr), ids);
    } else if (!strcmp(tok[0], "loadpins") && nt == 1) {
        *rc = tgl_chats_pins_load(g_chats);
        say("LOADPINS rc=%d", *rc);
    } else if (!strcmp(tok[0], "hidepins") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {
        tgl_chats_hide_pins(g_chats, pr);
    } else if (!strcmp(tok[0], "pinmsg") && nt == 3 && rest && parse_peer(tok[1], tok[2], &pr)) { /* pinmsg TYPE ID MSG PIN SILENT */
        int msg = 0, on = 0, silent = 0;
        sscanf(rest, "%d %d %d", &msg, &on, &silent);
        *rc = tgl_chats_pin_message(g_chats, pr, msg, on, silent);
        say("PINMSG rc=%d", *rc);
    } else if (!strcmp(tok[0], "gsearch") && rest) {                                  /* gsearch WORDS */
        tgl_peer none = { TGL_PEER_NONE, 0 };
        char words[600];
        snprintf(words, sizeof words, "%.100s%s%.100s%s%.300s", tok[1], nt > 2 ? " " : "", nt > 2 ? tok[2] : "", nt > 2 ? " " : "", nt > 2 ? rest : "");
        *rc = tgl_chats_search(g_chats, none, words);
        say("SEARCH rc=%d", *rc);
    } else if (!strcmp(tok[0], "csearch") && nt == 3 && rest && parse_peer(tok[1], tok[2], &pr)) { /* csearch TYPE ID WORDS */
        *rc = tgl_chats_search(g_chats, pr, rest);
        say("SEARCH rc=%d", *rc);
    } else if (!strcmp(tok[0], "searchmore")) {
        *rc = tgl_chats_search_more(g_chats);
        say("SEARCH rc=%d", *rc);
    } else if (!strcmp(tok[0], "hits")) {
        size_t i, n = tgl_chats_search_count(g_chats);
        say("HITS n=%lu total=%d more=%d wait=%d", (unsigned long)n, tgl_chats_search_total(g_chats),
            tgl_chats_search_has_more(g_chats), tgl_chats_search_wait(g_chats));
        for (i = 0; i < n; i++) {
            tgl_hit_view h;
            if (tgl_chats_search_at(g_chats, i, &h))
                say("HIT peer=%s:%lld id=%d\ttext=%s", ptype_name(h.peer.type), (long long)h.peer.id, h.msg.id, h.msg.text);
        }
    } else if ((!strcmp(tok[0], "jump") && nt == 2) || !strcmp(tok[0], "newer") || !strcmp(tok[0], "latest")) {
        size_t n;
        *rc = tok[0][0] == 'j' ? tgl_chats_jump(g_chats, atoi(tok[1]))
              : tok[0][0] == 'n' ? tgl_chats_load_newer(g_chats) : tgl_chats_latest(g_chats);
        n = tgl_chats_message_count(g_chats);
        {
            tgl_message_view a, b;
            int ha = n && tgl_chats_message_at(g_chats, 0, &a), hb = n && tgl_chats_message_at(g_chats, n - 1, &b);
            say("WINDOW rc=%d n=%lu first=%d last=%d detached=%d complete=%d", *rc, (unsigned long)n, ha ? a.id : 0, hb ? b.id : 0,
                tgl_chats_history_detached(g_chats), tgl_chats_history_complete(g_chats));
        }
    } else if (!strcmp(tok[0], "settyping") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) { /* settyping TYPE ID ACTION */
        *rc = tgl_chats_send_typing(g_chats, pr, atoi(rest));
        say("SETTYPING rc=%d", *rc);
    } else {
        return 0;
    }
    return 1;
}

static size_t parse_ids(const char *t, int64_t *out, size_t max)
{
    size_t n = 0;
    char *end;
    while (t && *t && *t != '-' && n < max) {
        out[n++] = strtoll(t, &end, 10);
        t = *end == ',' ? end + 1 : "";
    }
    return n;
}

/* g SUB TYPE ID [REST]: groups and channels (core/tgl_groups.h). */
static void groups_cmd(char *args)
{
    char sub[32] = "", type[16] = "", id[32] = "", *p = args, *w[3] = { sub, type, id };
    size_t cap[3] = { sizeof sub, sizeof type, sizeof id }, i, n = 0, nm = 0;
    int64_t ids[TGL_GROUPS_MAX_PICK], missing[TGL_GROUPS_MAX_PICK];
    tgl_peer pr, out;
    char link[320] = "", hash[80];
    int rc = TGL_ERR_ARG, v = 0;
    memset(&pr, 0, sizeof pr);
    memset(&out, 0, sizeof out);
    for (i = 0; i < 3; i++) {
        size_t k = strcspn(p, " ");
        if (k >= cap[i]) k = cap[i] - 1;
        memcpy(w[i], p, k);
        w[i][k] = 0;
        p += strcspn(p, " ");
        while (*p == ' ') p++;
        if (i == 0 && (!strcmp(sub, "parse") || !strcmp(sub, "check") || !strcmp(sub, "import") || !strcmp(sub, "channel") ||
                       !strcmp(sub, "create")))
            break;
    }
    if (type[0]) (void)parse_peer(type, id, &pr);
    if (!strcmp(sub, "rights")) {
        tgl_group_rights r;
        v = tgl_groups_rights(g_chats, pr, &r);
        if (!v) memset(&r, 0, sizeof r);
        say("RIGHTS ok=%d broadcast=%d member=%d creator=%d edit=%d add=%d remove=%d promote=%d invite=%d delete=%d leave=%d list=%d public=%d migrated=%lld",
            v, r.broadcast, r.member, r.creator, r.can_edit_info, r.can_add, r.can_remove, r.can_promote, r.can_invite, r.can_delete,
            r.can_leave, r.can_list, r.is_public, (long long)r.migrated.id);
        return;
    } else if (!strcmp(sub, "create")) {          /* g create IDS TITLE */
        char *t = strchr(p, ' ');
        if (t) *t++ = 0;
        n = parse_ids(p, ids, TGL_GROUPS_MAX_PICK);
        rc = tgl_groups_create(g_chats, t ? t : "", ids, n, &out, missing, &nm);
    } else if (!strcmp(sub, "channel")) {         /* g channel TITLE|ABOUT */
        char *a = strchr(p, '|');
        if (a) *a++ = 0;
        rc = tgl_groups_create_channel(g_chats, p, a ? a : "", &out);
    } else if (!strcmp(sub, "checkname")) {
        rc = tgl_groups_check_username(g_chats, pr, p, &v);
    } else if (!strcmp(sub, "setname")) {
        rc = tgl_groups_set_username(g_chats, pr, p);
    } else if (!strcmp(sub, "title")) {
        rc = tgl_groups_set_title(g_chats, pr, p);
    } else if (!strcmp(sub, "about")) {
        rc = tgl_groups_set_about(g_chats, pr, p);
    } else if (!strcmp(sub, "photo")) {
        static uint8_t buf[1 << 20];
        FILE *f = fopen(p, "rb");
        size_t got = f ? fread(buf, 1, sizeof buf, f) : 0;
        if (f) fclose(f);
        rc = tgl_groups_set_photo(g_chats, pr, buf, got);
    } else if (!strcmp(sub, "add")) {
        n = parse_ids(p, ids, TGL_GROUPS_MAX_PICK);
        rc = tgl_groups_add(g_chats, pr, ids, n, missing, &nm);
    } else if (!strcmp(sub, "members")) {         /* g members TYPE ID OFFSET [QUERY] */
        tgl_member m[TGL_GROUPS_PAGE];
        int next = 0, more = 0, total = 0;
        char *q = strchr(p, ' ');
        if (q) *q++ = 0;
        rc = tgl_groups_members(g_chats, pr, q ? q : "", atoi(p), m, &n, &next, &more, &total);
        for (i = 0; rc == TGL_OK && i < n; i++)
            say("MEMBER id=%lld role=%d self=%d edit=%d adm=%u\tname=%s", (long long)m[i].user_id, m[i].role, m[i].is_self,
                m[i].can_edit, m[i].adm, m[i].name);
        say("MEMBERS rc=%d n=%lu next=%d more=%d total=%d", rc, (unsigned long)n, next, more, total);
        return;
    } else if (!strcmp(sub, "remove")) {
        rc = tgl_groups_remove(g_chats, pr, strtoll(p, NULL, 10));
    } else if (!strcmp(sub, "admin")) {           /* g admin TYPE ID USER MASK */
        char *m = strchr(p, ' ');
        rc = tgl_groups_set_admin(g_chats, pr, strtoll(p, NULL, 10), m ? (unsigned)atoi(m + 1) : 0);
    } else if (!strcmp(sub, "leave")) {
        rc = tgl_groups_leave(g_chats, pr);
    } else if (!strcmp(sub, "delete")) {
        rc = tgl_groups_delete(g_chats, pr);
    } else if (!strcmp(sub, "link")) {
        rc = tgl_groups_invite_link(g_chats, pr, link, sizeof link);
    } else if (!strcmp(sub, "revoke")) {
        rc = tgl_groups_invite_revoke(g_chats, pr, p, link, sizeof link);
    } else if (!strcmp(sub, "parse")) {
        v = tgl_groups_parse_invite(p, hash, sizeof hash);
        say("PARSE ok=%d hash=%s", v, v ? hash : "");
        return;
    } else if (!strcmp(sub, "check")) {
        tgl_invite_info in;
        rc = tgl_groups_check_invite(g_chats, p, &in);
        if (rc != TGL_OK) memset(&in, 0, sizeof in);
        say("INVITE rc=%d already=%d peer=%s:%lld broadcast=%d request=%d members=%d photo=%lld\ttitle=%s", rc, in.already,
            ptype_name(in.peer.type), (long long)in.peer.id, in.broadcast, in.request_needed, in.members, (long long)in.photo_id, in.title);
        if (in.photo_id) {
            tgl_media_ref ref;
            int ww, hh;
            say("PREVIEWREF rc=%d", tgl_chats_profile_photo_ref(g_chats, in.photo_key, in.photo_id, 160, 160, &ref, &ww, &hh));
        }
        return;
    } else if (!strcmp(sub, "import")) {
        rc = tgl_groups_import_invite(g_chats, p, &out);
    } else if (!strcmp(sub, "join")) {
        rc = tgl_groups_join(g_chats, pr);
    } else if (!strcmp(sub, "sendlink")) {
        rc = tgl_groups_send_text(g_chats, pr, p);
    } else if (!strcmp(sub, "nextmention")) {
        rc = tgl_groups_next_mention(g_chats, pr, &v);
    } else if (!strcmp(sub, "readmention")) {
        rc = tgl_groups_mention_read(g_chats, pr, atoi(p));
    } else if (!strcmp(sub, "clearmentions")) {
        rc = tgl_groups_mentions_clear(g_chats, pr);
    }
    say("G rc=%d v=%d peer=%s:%lld link=%s", rc, v, ptype_name(out.type), (long long)out.id, link);
    for (i = 0; i < nm; i++)
        say("MISSING id=%lld", (long long)missing[i]);
}

#include "sched_cmds.h"
#include "e2e_cmds.h"

static int repl_cmd(tgl_client *c, char *line)
{
    char *tok[8];
    int nt = 0, rc = 0;
    char *p = line, *rest = NULL;
    tgl_peer pr;
    while (*p == ' ')
        p++;
    if (media_cmd(c, p))
        return 0;
    if (!strncmp(p, "s ", 2)) {
        sched_cmd(p + 2);
        say("DONE");
        return 0;
    }
    if (!strncmp(p, "b ", 2)) {
        bot_cmd(g_chats, p + 2);
        say("DONE");
        return 0;
    }
    if (!strncmp(p, "t ", 2)) {
        thread_cmd(g_chats, p + 2);
        say("DONE");
        return 0;
    }
    if (!strncmp(p, "rxfrom", 6)) {                    /* rxfrom [0|1|2] */
        int rc = p[6] ? tgl_chats_reactn_set_from(g_chats, atoi(p + 6)) : tgl_chats_reactn_load(g_chats);
        say("RXFROM rc=%d from=%d", rc, tgl_chats_reactn_from(g_chats));
        say("DONE");
        return 0;
    }
    if (!strncmp(p, "gf ", 3)) {
        gif_cmd(c, p + 3);
        say("DONE");
        return 0;
    }
    if (!strncmp(p, "e ", 2)) {
        e2e_cmd(g_chats, g_fs->dir, p + 2);
        say("DONE");
        return 0;
    }
    if (!strncmp(p, "g ", 2)) {
        groups_cmd(p + 2);
        say("DONE");
        return 0;
    }
    while (*p && nt < 3) {                           /* first words; "rest" is the free text of send/begin */
        tok[nt++] = p;
        while (*p && *p != ' ')
            p++;
        if (*p)
            *p++ = 0;
        while (*p == ' ')
            p++;
        if ((nt == 1 && (!strcmp(tok[0], "send") || !strcmp(tok[0], "begin") || !strcmp(tok[0], "vidbegin") || !strcmp(tok[0], "fbegin") || !strcmp(tok[0], "abegin") || !strcmp(tok[0], "pollnew"))) ||
            (nt == 2 && (!strcmp(tok[0], "pbegin") || !strcmp(tok[0], "psend") || !strcmp(tok[0], "add") || !strcmp(tok[0], "bookadd") || !strcmp(tok[0], "edit"))) ||
            (nt == 3 && (!strcmp(tok[0], "sendto") || !strcmp(tok[0], "pollvoters"))) || (nt == 2 && !strcmp(tok[0], "stk"))) {
            rest = p;
            break;
        }
    }
    if (nt == 0) {
        say("DONE");
        return 0;
    }
    if (!strcmp(tok[0], "stk") && nt >= 2) {
        stk_cmd(c, tok[1], rest ? rest : "");
    } else if (poll_cmd(g_chats, tok, nt, rest)) {
        /* handled */
    } else if (rich_cmd(g_chats, tok, nt)) {
        /* handled */
    } else if (nt > 0 && book_cmd(c, tok, nt, rest, &rc)) {
        /* handled */
    } else if (more_cmd(c, tok, nt, p, &rc)) {
        /* handled */
    } else if (!strcmp(tok[0], "quit")) {
        say("DONE");
        return -1;
    } else if (!strcmp(tok[0], "poll")) {
        rc = tgl_client_poll(c, nt > 1 ? atoi(tok[1]) : 100);
        say("POLL rc=%d", rc);
    } else if (!strcmp(tok[0], "sync")) {
        rc = tgl_chats_sync(g_chats);
        say("SYNC rc=%d needs=%d", rc, tgl_chats_needs_sync(g_chats));
    } else if (!strcmp(tok[0], "dialogs")) {
        print_dialogs(g_chats);
    } else if (!strcmp(tok[0], "archive")) {         /* the archive rows, then its counters */
        size_t i, n = tgl_chats_archive_count(g_chats);
        tgl_dialog_view d;
        tgl_archive_info ai;
        tgl_chats_archive_info(g_chats, &ai);
        say("ARCHIVE %lu loaded=%d complete=%d present=%d unread=%d chats=%d", (unsigned long)n, ai.loaded, ai.complete, ai.present,
            ai.unread_messages, ai.unread_chats);
        for (i = 0; i < n; i++)
            if (tgl_chats_archive_at(g_chats, i, &d))
                print_dialog(i, &d);
    } else if (!strcmp(tok[0], "amore")) {
        rc = tgl_chats_archive_load_more(g_chats);
        say("AMORE rc=%d", rc);
    } else if (!strcmp(tok[0], "setarch") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {   /* setarch TYPE ID 0|1 */
        rc = tgl_chats_set_archived(g_chats, pr, atoi(p));
        say("SETARCH rc=%d", rc);
    } else if (!strcmp(tok[0], "events")) {          /* drains the notification queue (tests) */
        tgl_notify_event ev[TGL_NOTIFY_SUMMARY_AFTER];
        size_t i, n = tgl_chats_notify_take(g_chats, ev, TGL_NOTIFY_SUMMARY_AFTER);
        say("EVENTS %lu pending=%lu", (unsigned long)n, (unsigned long)tgl_chats_notify_pending(g_chats));
        for (i = 0; i < n; i++) {
            char t[400], x[800], sn[400];
            say("EVENT peer=%s:%lld id=%d count=%d summary=%d silent=%d group=%d kind=%d date=%d rx=%d known=%d nopv=%d emoji=%s secret=%d\tsender=%s\ttitle=%s\ttext=%s",
                ptype_name(ev[i].peer.type), (long long)ev[i].peer.id, ev[i].msg_id, ev[i].count, ev[i].summary, ev[i].silent,
                ev[i].is_group, (int)ev[i].kind, ev[i].date, ev[i].reaction, ev[i].known, ev[i].no_preview, ev[i].emoji, ev[i].secret,
                oneline(ev[i].sender, sn, sizeof sn),
                oneline(ev[i].title, t, sizeof t), oneline(ev[i].text, x, sizeof x));
        }
    } else if (!strcmp(tok[0], "badge")) {
        say("BADGE %d", tgl_chats_unread_total(g_chats));
    } else if (!strcmp(tok[0], "more")) {
        rc = tgl_chats_load_more_dialogs(g_chats);
        say("MORE rc=%d", rc);
    } else if (!strcmp(tok[0], "open") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {
        rc = tgl_chats_open(g_chats, pr);
        say("OPEN rc=%d", rc);
    } else if (!strcmp(tok[0], "close")) {
        pr.type = TGL_PEER_NONE; pr.id = 0;
        say("OPEN rc=%d", tgl_chats_open(g_chats, pr));
    } else if (!strcmp(tok[0], "calls")) {
        size_t i, n;
        tgl_call_view cv;
        rc = tgl_chats_calls_load(g_chats, nt >= 2 && !strcmp(tok[1], "more"));
        n = tgl_chats_calls_count(g_chats);
        say("CALLS rc=%d n=%lu complete=%d", rc, (unsigned long)n, tgl_chats_calls_complete(g_chats));
        for (i = 0; i < n; i++)
            if (tgl_chats_call_at(g_chats, i, &cv) == TGL_OK)
                say("CALL id=%d date=%d out=%d missed=%d dur=%d user=%lld", cv.msg_id, cv.date, cv.outgoing, cv.missed, cv.duration, (long long)cv.user_id);
    } else if (!strcmp(tok[0], "calldel") && nt >= 2) {
        int id = atoi(tok[1]);
        rc = tgl_chats_calls_delete(g_chats, &id, 1);
        say("CALLDEL rc=%d n=%lu", rc, (unsigned long)tgl_chats_calls_count(g_chats));
    } else if (!strncmp(tok[0], "sh", 2) && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {   /* shared media */
        int cat = 0, more = 0;
        sscanf(p, "%d %d", &cat, &more);
        if (!strcmp(tok[0], "shcount")) {
            rc = tgl_chats_shared_counters(g_chats, pr);
            say("SHCOUNT rc=%d", rc);
        } else if (!strcmp(tok[0], "shload")) {
            rc = tgl_chats_shared_load(g_chats, pr, cat, more);
            say("SHLOAD rc=%d", rc);
        } else if (!strcmp(tok[0], "shclose")) {
            tgl_chats_shared_close(g_chats, pr);
        }
        print_shared(g_chats, pr, !strcmp(tok[0], "shcount") ? -1 : cat);
    } else if (!strcmp(tok[0], "older")) {
        rc = tgl_chats_load_older(g_chats);
        say("OLDER rc=%d", rc);
    } else if (!strcmp(tok[0], "msgs")) {
        print_messages(g_chats);
    } else if (!strcmp(tok[0], "read")) {
        rc = tgl_chats_mark_read(g_chats);
        say("READ rc=%d", rc);
    } else if (!strcmp(tok[0], "begin") && rest) {
        say("BEGIN local=%lld", (long long)tgl_chats_send_begin(g_chats, rest));
    } else if (!strcmp(tok[0], "send") && rest) {
        int64_t id = tgl_chats_send_begin(g_chats, rest);
        if (id < 0) { say("SEND local=%lld rc=%d", (long long)id, (int)id); }
        else { rc = tgl_chats_send_perform(g_chats, id); say("SEND local=%lld rc=%d", (long long)id, rc); }
    } else if (!strcmp(tok[0], "vmake") && nt == 3) {               /* vmake PATH MS: a synthetic OGG/Opus file (tests) */
        int ms = atoi(tok[2]), k = 0;
        tgl_voice_enc *e = tgl_voice_enc_new(0, 0);
        tgl_voice_info info;
        uint8_t *f = NULL;
        size_t fl = 0, i, done = 0, total = (size_t)ms * 16;
        int16_t pcm[1600];
        rc = e ? 0 : TGL_ERR_MEM;
        while (!rc && done < total) {
            size_t n = total - done < 1600 ? total - done : 1600;
            for (i = 0; i < n; i++) pcm[i] = (int16_t)(((done + i) * 37 % 400) * 60 - 12000 + (int)((done + i) / 800 % 7) * 500);
            rc = tgl_voice_enc_feed(e, pcm, n);
            done += n;
        }
        if (!rc) rc = tgl_voice_enc_finish(e, &info);
        if (!rc) rc = tgl_voice_enc_take(e, &f, &fl);
        if (!rc) {
            FILE *fp = fopen(tok[1], "wb");
            if (fp) { fwrite(f, 1, fl, fp); fclose(fp); } else rc = TGL_ERR_ARG;
            k = info.duration_ms;
        }
        free(f);
        tgl_voice_enc_free(e);
        say("VMAKE rc=%d bytes=%lu dur=%d", rc, (unsigned long)fl, k);
    } else if (!strcmp(tok[0], "vinfo") && nt == 2) {                /* vinfo PATH: what the decoder makes of a file */
        size_t n = 0;
        char *f = read_file(tok[1], &n);
        tgl_voice_dec *d = NULL;
        long frames = 0;
        int r = f ? tgl_voice_dec_open((const uint8_t *)f, n, 16000, &d) : TGL_ERR_ARG, got;
        int16_t pcm[1000];
        while (r == TGL_OK && (got = tgl_voice_dec_read(d, pcm, 1000)) > 0) frames += got;
        say("VINFO rc=%d dur=%d channels=%d frames=%ld", r, d ? tgl_voice_dec_duration_ms(d) : 0, d ? tgl_voice_dec_channels(d) : 0, frames);
        tgl_voice_dec_free(d);
        free(f);
    } else if (!strcmp(tok[0], "mp4info") && nt == 2) {              /* mp4info PATH: what the box reader makes of a file */
        size_t n = 0;
        char *f = read_file(tok[1], &n);
        tgl_mp4_info mi;
        int r = f ? tgl_mp4_probe((const uint8_t *)f, n, &mi) : TGL_ERR_ARG;
        if (!f) memset(&mi, 0, sizeof mi);
        say("MP4INFO rc=%d w=%d h=%d profile=%d level=%d dur=%lld audio=%d play3gs=%d playa4=%d playa5=%d", r, mi.width, mi.height,
            mi.avc_profile, mi.avc_level, (long long)mi.duration_ms, mi.has_audio, (int)tgl_video_can_play(&mi, TGL_VDEV_3GS),
            (int)tgl_video_can_play(&mi, TGL_VDEV_A4), (int)tgl_video_can_play(&mi, TGL_VDEV_A5));
        free(f);
    } else if (!strcmp(tok[0], "webpinfo") && nt == 2) {             /* webpinfo PATH: what the sticker decoder makes of a file */
        size_t n = 0;
        char *f = read_file(tok[1], &n);
        uint8_t *px = NULL;
        int w = 0, h = 0, r = f ? tgl_webp_decode((const uint8_t *)f, n, &px, &w, &h) : TGL_ERR_ARG;
        say("WEBPINFO rc=%d w=%d h=%d", r, w, h);
        free(px);
        free(f);
    } else if ((!strcmp(tok[0], "vbegin") || !strcmp(tok[0], "vsend")) && nt >= 2) {   /* vbegin|vsend PATH [WAVEBYTE] */
        size_t n = 0;
        char *f = read_file(tok[1], &n);
        uint8_t wave[TGL_VOICE_WAVE_BYTES];
        int64_t id;
        memset(wave, nt == 3 ? atoi(tok[2]) : 0x55, sizeof wave);
        id = f ? tgl_chats_send_voice_begin(g_chats, (const uint8_t *)f, n, 0, wave) : TGL_ERR_ARG;
        free(f);
        if (id < 0 || !strcmp(tok[0], "vbegin")) {
            say("VBEGIN local=%lld", (long long)id);
        } else {
            rc = tgl_chats_send_perform(g_chats, id);
            say("VSEND local=%lld rc=%d", (long long)id, rc);
        }
    } else if ((!strcmp(tok[0], "pbegin") || !strcmp(tok[0], "psend")) && nt >= 2) {   /* pbegin|psend JPEGPATH [CAPTION] */
        size_t n = 0;
        char *f = read_file(tok[1], &n);
        int64_t id = f ? tgl_chats_send_photo_begin(g_chats, (const uint8_t *)f, n, rest) : TGL_ERR_ARG;
        free(f);
        if (id < 0 || !strcmp(tok[0], "pbegin")) {
            say("PBEGIN local=%lld", (long long)id);
        } else {
            rc = tgl_chats_send_perform(g_chats, id);
            say("PSEND local=%lld rc=%d", (long long)id, rc);
        }
    } else if (!strcmp(tok[0], "pdata") && nt == 3) {                /* pdata LOCAL PATH: the JPEG held for a pending photo */
        const uint8_t *d = NULL;
        size_t n = 0;
        int ok = tgl_chats_send_photo_data(g_chats, atoll(tok[1]), &d, &n);
        if (ok) { FILE *fp = fopen(tok[2], "wb"); if (fp) { fwrite(d, 1, n, fp); fclose(fp); } else ok = 0; }
        say("PDATA ok=%d bytes=%lu", ok, (unsigned long)n);
    } else if (!strcmp(tok[0], "ttl") && nt == 3) {                  /* ttl LOCAL SECONDS: view once / timer for a pending media */
        int trc = tgl_chats_send_set_ttl(g_chats, atoll(tok[1]), atoi(tok[2]));
        say("TTL rc=%d now=%d", trc, tgl_chats_send_ttl(g_chats, atoll(tok[1])));
    } else if (!strcmp(tok[0], "reply") && nt == 3) {                /* reply LOCAL MSGID: the pending message answers MSGID */
        say("REPLY rc=%d", tgl_chats_send_set_reply(g_chats, atoll(tok[1]), atoi(tok[2])));
    } else if (!strcmp(tok[0], "rpreview") && nt == 2) {             /* rpreview MSGID: preview of a replied-to message of the open chat */
        tgl_reply_preview pv;
        char x[600], nm[300];
        tgl_chats_reply_preview(g_chats, tgl_chats_opened(g_chats), atoi(tok[1]), &pv);
        say("RPREVIEW state=%d kind=%d ttl=%d expired=%d from=%lld\tname=%s\ttext=%s", pv.state, (int)pv.kind, pv.ttl, pv.expired, (long long)pv.from_id,
            oneline(pv.from_name, nm, sizeof nm), oneline(pv.text, x, sizeof x));
    } else if (!strcmp(tok[0], "rfetch")) {
        say("RFETCH rc=%d", tgl_chats_reply_fetch(g_chats));
    } else if (!strcmp(tok[0], "vstep") && nt >= 2) {                /* vstep LOCAL [COUNT]: stops at the first 1 or error */
        int cnt = nt == 3 ? atoi(tok[2]) : 1, i;
        size_t sent = 0, total = 0;
        for (i = 0; i < cnt; i++) {
            rc = tgl_chats_send_step(g_chats, atoll(tok[1]));
            if (rc != 0) break;
        }
        tgl_chats_send_progress(g_chats, atoll(tok[1]), &sent, &total);
        say("VSTEP rc=%d sent=%lu total=%lu", rc, (unsigned long)sent, (unsigned long)total);
    } else if (!strcmp(tok[0], "sentid") && tok[1]) {       /* sentid LOCAL: what became of a message we sent */
        tgl_peer sp;
        int sid = 0, src;
        memset(&sp, 0, sizeof sp);
        src = tgl_chats_sent_id(g_chats, atoll(tok[1]), &sp, &sid);
        say("SENTID rc=%d peer=%lld id=%d", src, (long long)sp.id, sid);
    } else if (!strcmp(tok[0], "vidbegin") && rest) {   /* vidbegin PATH THUMB W H MS ROUND AUDIO [CAPTION] */
        char path[256], tpath[256], cap[256] = "";
        tgl_video_out vo;
        size_t tn = 0;
        char *th;
        int64_t id = TGL_ERR_ARG;
        memset(&vo, 0, sizeof vo);
        if (sscanf(rest, "%255s %255s %d %d %d %d %d %255[^\n]", path, tpath, &vo.w, &vo.h, &vo.duration_ms, &vo.round, &vo.has_audio, cap) >= 7) {
            th = read_file(tpath, &tn);
            vo.path = path; vo.thumb = (const uint8_t *)th; vo.thumb_len = tn; vo.caption = cap;
            id = tgl_chats_send_video_begin(g_chats, &vo);
            free(th);
        }
        say("VIDBEGIN local=%lld", (long long)id);
    } else if (!strcmp(tok[0], "fbegin") && rest) {     /* fbegin TYPE ID PATH|NAME|MIME|CAPTION|THUMB|W H ; TYPE - = open chat */
        char buf[900], *f[6] = { 0 }, *q, *th = NULL;
        char ty[16], id_s[32];
        tgl_file_out fo;
        size_t tn = 0;
        int64_t id = TGL_ERR_ARG;
        int i, off = 0;
        memset(&fo, 0, sizeof fo);
        if (sscanf(rest, "%15s %31s %n", ty, id_s, &off) == 2 && off > 0 && (!strcmp(ty, "-") || parse_peer(ty, id_s, &fo.peer))) {
            snprintf(buf, sizeof buf, "%s", rest + off);
            for (i = 0, q = buf; i < 6 && q; i++) {
                f[i] = q;
                if ((q = strchr(q, '|')) != NULL) *q++ = 0;
            }
            if (i == 6) {
                if (f[4][0]) th = read_file(f[4], &tn);
                fo.path = f[0]; fo.name = f[1]; fo.mime = f[2]; fo.caption = f[3];
                fo.thumb = (const uint8_t *)th; fo.thumb_len = tn;
                (void)sscanf(f[5], "%d %d", &fo.w, &fo.h);
                id = tgl_chats_send_file_begin(g_chats, &fo);
                free(th);
            }
        }
        say("FBEGIN local=%lld", (long long)id);
    } else if (!strcmp(tok[0], "album") && nt == 3) {      /* album LOCAL ALBUM: join */
        say("ALBUM rc=%d", tgl_chats_send_set_album(g_chats, atoll(tok[1]), atoll(tok[2])));
    } else if (!strcmp(tok[0], "adiscard") && nt == 2) {
        say("ADISCARD next=%lld", (long long)tgl_chats_send_album_discard(g_chats, atoll(tok[1])));
    } else if (!strcmp(tok[0], "aretry") && nt == 2) {
        say("ARETRY rc=%d", tgl_chats_send_album_retry(g_chats, atoll(tok[1])));
    } else if (!strcmp(tok[0], "vprog") && nt == 2) {
        size_t sent = 0, total = 0;
        int ok = tgl_chats_send_progress(g_chats, atoll(tok[1]), &sent, &total);
        say("VPROG ok=%d sent=%lu total=%lu", ok, (unsigned long)sent, (unsigned long)total);
    } else if (!strcmp(tok[0], "secretshown") && nt == 2) {          /* the content of MSGID of the open chat is on screen */
        rc = tgl_chats_secret_shown(g_chats, tgl_chats_opened(g_chats), atoi(tok[1]));
        say("SECRETSHOWN rc=%d need=%d", rc, tgl_chats_needs_sync(g_chats));
    } else if (!strcmp(tok[0], "snapdump") && nt == 2) {             /* the plaintext of the cache, to search it */
        uint8_t *p = NULL;
        size_t pn = 0;
        FILE *f;
        rc = tgl_chats_export(g_chats, &p, &pn);
        if (rc == TGL_OK && (f = fopen(tok[1], "wb")) != NULL) { fwrite(p, 1, pn, f); fclose(f); }
        free(p);
        say("SNAPDUMP rc=%d bytes=%lu", rc, (unsigned long)pn);
    } else if (!strcmp(tok[0], "vlisten") && nt == 2) {              /* vlisten MSGID: in the open chat */
        rc = tgl_chats_voice_listened(g_chats, tgl_chats_opened(g_chats), atoi(tok[1]));
        say("VLISTEN rc=%d", rc);
    } else if (!strcmp(tok[0], "vbig") && nt == 2) {
        tgl_chats_set_upload_big(g_chats, (size_t)atol(tok[1]));
        say("VBIG");
    } else if (!strcmp(tok[0], "perform") && nt == 2) {
        rc = tgl_chats_send_perform(g_chats, atoll(tok[1]));
        say("PERFORM rc=%d", rc);
    } else if (!strcmp(tok[0], "discard") && nt == 2) {
        say("DISCARD rc=%d", tgl_chats_send_discard(g_chats, atoll(tok[1])));
    } else if (!strcmp(tok[0], "stale")) {
        tgl_chats_mark_stale(g_chats);
        say("STALE");
    } else if (!strcmp(tok[0], "reconnect")) {
        tgl_client_disconnect(c);
        rc = tgl_client_connect(c);
        if (rc == TGL_OK)
            tgl_chats_mark_stale(g_chats);
        say("RECONNECT rc=%d", rc);
    } else if (!strcmp(tok[0], "clear")) {
        tgl_chats_clear(g_chats);
        say("CLEARED");
    } else if (!strcmp(tok[0], "contacts")) {
        size_t i, n = tgl_chats_contact_count(g_chats);
        tgl_user_view u;
        say("CONTACTS %lu loaded=%d crev=%u", (unsigned long)n, tgl_chats_contacts_loaded(g_chats), tgl_chats_contacts_rev(g_chats));
        for (i = 0; i < n; i++)
            if (tgl_chats_contact_at(g_chats, i, &u))
                print_uview(&u);
    } else if (!strcmp(tok[0], "loadcontacts")) {
        rc = tgl_chats_load_contacts(g_chats);
        say("LOADCONTACTS rc=%d", rc);
    } else if (!strcmp(tok[0], "loadself")) {
        rc = tgl_chats_load_self(g_chats);
        say("LOADSELF rc=%d", rc);
    } else if (!strcmp(tok[0], "user") && nt == 2) {
        tgl_user_view u;
        if (tgl_chats_user_find(g_chats, atoll(tok[1]), &u))
            print_uview(&u);
        else
            say("NOUSER");
    } else if (!strcmp(tok[0], "edit") && nt == 2 && rest) {          /* edit MSGID TEXT: in the open chat */
        rc = tgl_chats_edit_message(g_chats, tgl_chats_opened(g_chats), atoi(tok[1]), rest);
        say("EDIT rc=%d", rc);
    } else if ((!strcmp(tok[0], "delete") || !strcmp(tok[0], "deletein")) && nt == 3) {   /* delete IDS all|me: open chat */
        int ids[101];
        size_t n = 0;
        char *q = tok[1], *e;
        while (*q && n < 101) {
            ids[n++] = (int)strtol(q, &e, 10);
            if (e == q) break;
            q = *e == ',' ? e + 1 : e;
        }
        rc = tgl_chats_delete_messages(g_chats, tgl_chats_opened(g_chats), ids, n, !strcmp(tok[2], "all"));
        say("DELETE rc=%d", rc);
    } else if (!strcmp(tok[0], "forward") && nt == 3) {               /* forward IDS TYPE:ID, from the open chat */
        int ids[101];
        size_t n = 0;
        char *q = tok[1], *e, *colon = strchr(tok[2], ':');
        tgl_peer to;
        if (!colon) { say("FORWARD rc=%d", TGL_ERR_ARG); }
        else {
            *colon = 0;
            while (*q && n < 101) {
                ids[n++] = (int)strtol(q, &e, 10);
                if (e == q) break;
                q = *e == ',' ? e + 1 : e;
            }
            if (!parse_peer(tok[2], colon + 1, &to)) rc = TGL_ERR_ARG;
            else rc = tgl_chats_forward_messages(g_chats, tgl_chats_opened(g_chats), ids, n, to);
            say("FORWARD rc=%d", rc);
        }
    } else if (!strcmp(tok[0], "rights") && nt == 2) {
        tgl_msg_rights r;
        int ok = tgl_chats_message_rights(g_chats, tgl_chats_opened(g_chats), atoi(tok[1]), &r);
        say("RIGHTS known=%d copy=%d edit=%d dm=%d da=%d da_only=%d fwd=%d", ok, r.can_copy, r.can_edit, r.can_delete_me,
            r.can_delete_all, r.delete_for_all_only, r.can_forward);
    } else if (!strcmp(tok[0], "deleted")) {
        tgl_deleted_event ev[8];
        size_t i, n = tgl_chats_deleted_take(g_chats, ev, 8);
        say("DELETED %lu", (unsigned long)n);
        for (i = 0; i < n; i++)
            say("DEL channel=%lld id=%d", (long long)ev[i].channel_id, ev[i].msg_id);
    } else if (!strcmp(tok[0], "limits")) {
        tgl_client_limits L;
        tgl_client_get_limits(c, &L);
        say("LIMITS edit=%d revoke=%d revoke_pm=%d inbox=%d fwd_max=%d server=%d", L.edit_time, L.revoke_time, L.revoke_pm_time,
            L.revoke_pm_inbox, L.forwarded_max, L.from_server);
    } else if (!strcmp(tok[0], "seen") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {      /* seen TYPE ID MSG */
        static tgl_seen_list sl;
        tgl_seen_limits lim;
        tgl_user_view u;
        int i;
        rc = tgl_seen_load(g_chats, pr, atoi(p), &sl);
        tgl_seen_get_limits(g_chats, &lim);
        say("SEEN rc=%d status=%d n=%d size=%d period=%d pm=%d loaded=%d", rc, rc ? 0 : (int)sl.status, rc ? 0 : sl.count,
            lim.size_threshold, lim.expire_period, lim.pm_expire_period, lim.loaded);
        for (i = 0; rc == 0 && i < sl.count; i++) {
            int known = tgl_chats_user_find(g_chats, sl.e[i].user_id, &u);
            say("READER id=%lld date=%d known=%d\tname=%s", (long long)sl.e[i].user_id, sl.e[i].date, known, known ? u.first_name : "");
        }
    } else if (!strcmp(tok[0], "profile") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {
        tgl_profile_view v;
        char ab[2200], iv[400];
        rc = tgl_chats_load_profile(g_chats, pr);
        if (rc == TGL_OK && tgl_chats_profile_view(g_chats, pr, &v))
            say("PROFILE rc=%d loaded=%d common=%d members=%d online=%d blocked=%d ptotal=%d pcount=%d\tabout=%s\tinvite=%s", rc, v.loaded,
                v.common_chats, v.members, v.online, v.blocked, v.photo_total, v.photo_count, oneline(v.about, ab, sizeof ab),
                oneline(v.invite_link, iv, sizeof iv));
        else
            say("PROFILE rc=%d", rc);
    } else if (!strcmp(tok[0], "pview") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {
        tgl_profile_view v;
        char ab[2200], iv[400];
        if (tgl_chats_profile_view(g_chats, pr, &v))
            say("PVIEW loaded=%d common=%d members=%d online=%d blocked=%d ptotal=%d pcount=%d\tabout=%s\tinvite=%s", v.loaded,
                v.common_chats, v.members, v.online, v.blocked, v.photo_total, v.photo_count, oneline(v.about, ab, sizeof ab),
                oneline(v.invite_link, iv, sizeof iv));
        else
            say("PVIEW unknown");
    } else if (!strcmp(tok[0], "pphotos") && nt >= 3 && parse_peer(tok[1], tok[2], &pr)) {   /* pphotos TYPE ID [more] */
        size_t i, n;
        int total = 0;
        rc = tgl_chats_load_profile_photos(g_chats, pr, *p != 0);
        n = tgl_chats_profile_photo_count(g_chats, pr, &total);
        say("PPHOTOS rc=%d n=%lu total=%d", rc, (unsigned long)n, total);
        for (i = 0; i < n; i++) {
            int64_t id = 0;
            int w = 0, h = 0;
            tgl_media_ref ref;
            if (tgl_chats_profile_photo_at(g_chats, pr, i, &id, &w, &h) &&
                tgl_chats_profile_photo_ref(g_chats, pr, id, 100, 100, &ref, NULL, NULL) == TGL_OK)
                say("PPHOTO %lu id=%lld w=%d h=%d dc=%d thumb=%s msg=%d", (unsigned long)i, (long long)id, w, h, ref.dc_id, ref.thumb_type, ref.msg_id);
        }
    } else if (!strcmp(tok[0], "mute") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {   /* mute TYPE ID SECONDS */
        rc = tgl_chats_set_mute(g_chats, pr, atoi(p));          /* p: what follows the third word */
        say("MUTE rc=%d", rc);
    } else if (!strcmp(tok[0], "info") && nt == 3 && parse_peer(tok[1], tok[2], &pr)) {
        tgl_dialog_view d;
        if (tgl_chats_peer_info(g_chats, pr, &d))
            print_dialog(0, &d);
        else
            say("NOINFO");
    } else if (!strcmp(tok[0], "add") && nt == 2) {          /* add PHONE FIRST [LAST] */
        char *first = rest, *last = NULL;
        tgl_peer out;
        if (first && (last = strchr(first, ' ')) != NULL) {
            *last++ = 0;
            while (*last == ' ') last++;
        }
        rc = tgl_chats_add_contact(g_chats, tok[1], first ? first : "", last ? last : "", &out);
        say("ADD rc=%d peer=%s:%lld", rc, ptype_name(rc == TGL_OK ? out.type : TGL_PEER_NONE), (long long)(rc == TGL_OK ? out.id : 0));
    } else if (!strcmp(tok[0], "addknown") && nt == 3) {
        rc = tgl_chats_add_known_contact(g_chats, atoll(tok[1]), tok[2], "");
        say("ADDKNOWN rc=%d", rc);
    } else if (!strcmp(tok[0], "delcontact") && nt == 2) {
        rc = tgl_chats_delete_contact(g_chats, atoll(tok[1]));
        say("DELCONTACT rc=%d", rc);
    } else if (!strcmp(tok[0], "resolve") && nt <= 2) {
        tgl_peer out;
        rc = tgl_chats_resolve_username(g_chats, nt == 2 ? tok[1] : "", &out);
        say("RESOLVE rc=%d peer=%s:%lld", rc, ptype_name(rc == TGL_OK ? out.type : TGL_PEER_NONE), (long long)(rc == TGL_OK ? out.id : 0));
    } else if (!strcmp(tok[0], "savecache")) {
        cache_save(c, 1);
        say("SAVECACHE");
    } else if (!strcmp(tok[0], "logout")) {
        rc = tgl_login_log_out(c);
        if (rc == TGL_OK) { tgl_chats_e2e_wipe(g_chats); tgl_chats_clear(g_chats); tgl_book_clear(g_book); book_delete_file(); g_book_saved_rev = tgl_book_rev(g_book); cache_delete(); }
        say("LOGOUT rc=%d", rc);
    } else if (!strcmp(tok[0], "state")) {
        tgl_peer o = tgl_chats_opened(g_chats);
        say("STATE cache=%s cacherev=%u dialogs=%d dcomplete=%d history=%d hcomplete=%d needs=%d drev=%u mrev=%u open=%s:%lld",
            g_cache_state, tgl_chats_cache_rev(g_chats),
            tgl_chats_dialogs_loaded(g_chats), tgl_chats_dialogs_complete(g_chats), tgl_chats_history_loaded(g_chats),
            tgl_chats_history_complete(g_chats), tgl_chats_needs_sync(g_chats), tgl_chats_dialogs_rev(g_chats),
            tgl_chats_messages_rev(g_chats), ptype_name(o.type), (long long)o.id);
    } else {
        say("UNKNOWN");
    }
    if (rc == TGL_ERR_RPC)
        report(c, rc);
    if (rc == TGL_ERR_LOGGED_OUT) {
        say("LOGGED_OUT");
        cache_delete();
    }
    cache_save(c, 0);
    book_save(c, 0);
    say("DONE");
    return 0;
}

static int cmd_repl(tgl_client *c)
{
    char line[16384];
    for (;;) {
        int r;
        if (!read_line(line, sizeof line, 0))
            break;
        r = repl_cmd(c, line);
        if (r == -1)
            break;
    }
    cache_save(c, 0);
    return 0;
}

static void usage(const char *a0)
{
    fprintf(stderr, "usage: %s [--test | --prod | --host H --port P --key-file F] [--store DIR] [--schema PATH] "
                    "[--no-poll] login|status|logout|reset|chats [all]|history TYPE ID [PAGES]|send TYPE ID TEXT|repl\n", a0);
}

int main(int argc, char **argv)
{
    int i, test_env = 1, port = 0, no_poll = 0, api_id = 0, rc;
    const char *host = NULL, *keyfile = NULL, *store = NULL, *schema = "schema/api.tl", *cmd = NULL, *env;
    const char *pos[8];
    int npos = 0;
    char sendtext[8192];
    char hash[128], storedir[1024], *text;
    size_t tn = 0;
    tgl_rsa_key custom;
    fstore fs;
    tgl_client_config cfg;
    tgl_client *c;
    char err[256];

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--test")) { test_env = 1; host = NULL; }
        else if (!strcmp(argv[i], "--prod")) { test_env = 0; host = NULL; }
        else if (!strcmp(argv[i], "--host") && i + 1 < argc) { host = argv[++i]; test_env = 0; }
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--key-file") && i + 1 < argc) keyfile = argv[++i];
        else if (!strcmp(argv[i], "--store") && i + 1 < argc) store = argv[++i];
        else if (!strcmp(argv[i], "--schema") && i + 1 < argc) schema = argv[++i];
        else if (!strcmp(argv[i], "--no-poll")) no_poll = 1;
        else if (cmd && !strcmp(cmd, "send") && npos >= 3) {         /* the text may start with '-' */
            size_t o = strlen(sendtext);
            if (o + strlen(argv[i]) + 2 >= sizeof sendtext) { usage(argv[0]); return 2; }
            snprintf(sendtext + o, sizeof sendtext - o, "%s%s", o ? " " : "", argv[i]);
        }
        else if (argv[i][0] != '-' && !cmd) { cmd = argv[i]; pos[npos++] = cmd; sendtext[0] = 0; }
        else if (argv[i][0] != '-' && cmd && npos < 8 && (!strcmp(cmd, "chats") || !strcmp(cmd, "history") || !strcmp(cmd, "send")))
            pos[npos++] = argv[i];
        else { usage(argv[0]); return 2; }
    }
    if (!cmd || (strcmp(cmd, "login") && strcmp(cmd, "status") && strcmp(cmd, "logout") && strcmp(cmd, "reset") &&
                 strcmp(cmd, "chats") && strcmp(cmd, "history") && strcmp(cmd, "send") && strcmp(cmd, "repl")) ||
        (!strcmp(cmd, "chats") && (npos > 2 || (npos == 2 && strcmp(pos[1], "all")))) ||
        (!strcmp(cmd, "history") && (npos < 3 || npos > 4)) || (!strcmp(cmd, "send") && (npos < 3 || !sendtext[0])) ||
        (host && (port <= 0 || port > 65535 || !keyfile)) || (!host && (keyfile || port))) {
        usage(argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);

    if (!store) {
        const char *home = getenv("HOME");
        if (!home || !*home) {
            fprintf(stderr, "no --store and no HOME\n");
            return 2;
        }
        snprintf(storedir, sizeof storedir, "%s/.legacygram-test", home);
        store = storedir;
    }
    if (strlen(store) >= sizeof fs.dir || ensure_dir(store) != 0) {
        fprintf(stderr, "cannot prepare the store directory\n");
        return 2;
    }
    snprintf(fs.dir, sizeof fs.dir, "%s", store);
    while (strlen(fs.dir) > 1 && fs.dir[strlen(fs.dir) - 1] == '/')
        fs.dir[strlen(fs.dir) - 1] = 0;
    g_fs = &fs;
    g_test_env = test_env;

    /* api_id / api_hash: environment first, then the secrets header. Never printed. */
    hash[0] = 0;
    env = getenv("TGL_API_ID");
    if (env && *env)
        api_id = atoi(env);
    env = getenv("TGL_API_HASH");
    if (env && *env && strlen(env) < sizeof hash)
        snprintf(hash, sizeof hash, "%s", env);
    if (api_id <= 0 || !hash[0]) {
        int id2 = 0;
        char h2[128] = "", path[1200];
        if (!secrets_from_header("ios/TGLApp/TGLSecrets.h", &id2, h2, sizeof h2)) {
            const char *slash = strrchr(argv[0], '/');
            if (slash) {
                snprintf(path, sizeof path, "%.*s/../ios/TGLApp/TGLSecrets.h", (int)(slash - argv[0]), argv[0]);
                secrets_from_header(path, &id2, h2, sizeof h2);
            }
        }
        if (api_id <= 0) api_id = id2;
        if (!hash[0]) snprintf(hash, sizeof hash, "%s", h2);
    }
    if (api_id <= 0 || !hash[0]) {
        if (strcmp(cmd, "reset") != 0) {
            fprintf(stderr, "api_id / api_hash missing: set TGL_API_ID and TGL_API_HASH\n");
            return 2;
        }
        api_id = 1;
        snprintf(hash, sizeof hash, "-");
    }

    text = read_file(schema, &tn);
    if (!text) {
        fprintf(stderr, "cannot read schema %s\n", schema);
        return 2;
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.api_id = api_id;
    cfg.api_hash = hash;
    cfg.device_model = "legacygram-cli";
    cfg.system_version = "host";
    cfg.app_version = "0.1";
    cfg.lang_code = "en";
    cfg.test_env = test_env;
    cfg.on_update = on_update;
    cfg.storage.ctx = &fs;
    cfg.storage.load = fs_load;
    cfg.storage.save = fs_save;
    cfg.storage.remove = fs_remove;
    if (host) {
        if (load_key_file(keyfile, &custom) != 0) {
            fprintf(stderr, "cannot read key file\n");
            free(text);
            return 2;
        }
        cfg.override_host = host;
        cfg.override_port = port;
        cfg.override_key = &custom;
    }
    c = tgl_client_new(&cfg, text, tn, err, sizeof err);
    free(text);
    tgl_wipe(hash, sizeof hash);
    if (!c) {
        fprintf(stderr, "client: %s\n", err);
        return 2;
    }
    if (!strcmp(cmd, "login")) rc = cmd_login(c, no_poll);
    else if (!strcmp(cmd, "status")) rc = cmd_status(c, no_poll);
    else if (!strcmp(cmd, "logout")) rc = cmd_logout(c);
    else if (!strcmp(cmd, "reset")) rc = cmd_reset(c);
    else {
        tgl_peer pr;
        int code = 0;
        if (!strcmp(cmd, "chats") || !strcmp(cmd, "repl") || parse_peer(pos[1], pos[2], &pr)) {
            if ((!strcmp(cmd, "repl") ? chat_setup_offline(c, &code) : chat_setup(c, &code)) != 0) rc = code;
            else if (!strcmp(cmd, "chats")) rc = cmd_chats(c, npos == 2);
            else if (!strcmp(cmd, "repl")) rc = cmd_repl(c);
            else if (!strcmp(cmd, "history")) rc = cmd_history(c, pr, npos == 4 ? atoi(pos[3]) : 1);
            else rc = cmd_send(c, pr, sendtext);
        } else {
            usage(argv[0]);
            rc = 2;
        }
        tgl_media_free(g_media);
        g_media = NULL;
        tgl_stickers_free(g_stk);
        g_stk = NULL;
        tgl_book_free(g_book);
        g_book = NULL;
        book_in_clear();
        tgl_chats_free(g_chats);
        g_chats = NULL;
    }
    tgl_client_free(c);
    return rc;
}
