/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TCP "abridged" transport with deadlines on a monotonic clock. POSIX only. */
#include "tgl_transport.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/types.h>
#ifdef __APPLE__
#include <mach/mach_time.h>
#endif

#define TGL_MAX_PACKET (16u * 1024u * 1024u)

/* Monotonic clock in milliseconds (clock_gettime does not exist on iOS 6). */
static int64_t mono_ms(void)
{
#ifdef __APPLE__
    static mach_timebase_info_data_t tb;
    uint64_t t;
    if (tb.denom == 0)
        mach_timebase_info(&tb);
    t = mach_absolute_time();
    /* ns = t * numer / denom, without overflow */
    return (int64_t)(((t / tb.denom) * tb.numer + (t % tb.denom) * tb.numer / tb.denom) / 1000000u);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

typedef struct { int infinite; int64_t end; } deadline_t;

static deadline_t dl_start(int timeout_ms)
{
    deadline_t d;
    d.infinite = timeout_ms < 0;
    d.end = d.infinite ? 0 : mono_ms() + timeout_ms;
    return d;
}

/* remaining ms for poll(): -1 infinite, 0 expired. */
static int dl_left(const deadline_t *d)
{
    int64_t left;
    if (d->infinite)
        return -1;
    left = d->end - mono_ms();
    if (left < 0)
        return 0;
    if (left > 0x7fffffff)
        return 0x7fffffff;
    return (int)left;
}

/* 1 = ready, 0 = timeout, -1 = error */
static int wait_fd(int fd, short ev, const deadline_t *d)
{
    for (;;) {
        struct pollfd p;
        int r;
        p.fd = fd; p.events = ev; p.revents = 0;
        r = poll(&p, 1, dl_left(d));
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0) {
            if (!d->infinite && dl_left(d) > 0)
                continue;
            return 0;
        }
        return 1;
    }
}

static int set_nonblock(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0)
        return -1;
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

int tgl_conn_open(tgl_conn *c, const char *host, int port, int timeout_ms)
{
    struct sockaddr_storage ss;
    socklen_t sl;
    deadline_t d;
    int fd, one = 1, r;

    if (!c || !host || port <= 0 || port > 65535)
        return TGL_ERR_ARG;
    c->fd = -1; c->sent_init = 0; c->last_error = 0; c->stall_ms = 0;
    memset(&ss, 0, sizeof ss);
    {
        struct sockaddr_in *a4 = (struct sockaddr_in *)&ss;
        struct sockaddr_in6 *a6 = (struct sockaddr_in6 *)&ss;
        if (inet_pton(AF_INET, host, &a4->sin_addr) == 1) {
            a4->sin_family = AF_INET;
            a4->sin_port = htons((uint16_t)port);
            sl = sizeof *a4;
        } else if (inet_pton(AF_INET6, host, &a6->sin6_addr) == 1) {
            a6->sin6_family = AF_INET6;
            a6->sin6_port = htons((uint16_t)port);
            sl = sizeof *a6;
        } else {
            return TGL_ERR_ARG;
        }
    }
    d = dl_start(timeout_ms);
    fd = socket(ss.ss_family, SOCK_STREAM, 0);
    if (fd < 0)
        return TGL_ERR_NET;
    if (set_nonblock(fd) < 0) {
        close(fd);
        return TGL_ERR_NET;
    }
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    for (;;) {
        r = connect(fd, (struct sockaddr *)&ss, sl);
        if (r == 0 || errno != EINTR)
            break;
    }
    if (r < 0) {
        int w;
        if (errno != EINPROGRESS && errno != EINTR) {
            close(fd);
            return TGL_ERR_NET;
        }
        w = wait_fd(fd, POLLOUT, &d);
        if (w == 0) {
            close(fd);
            return TGL_ERR_TIMEOUT;
        }
        if (w < 0) {
            close(fd);
            return TGL_ERR_NET;
        }
        {
            int err = 0;
            socklen_t el = sizeof err;
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) < 0 || err != 0) {
                close(fd);
                return TGL_ERR_NET;
            }
        }
    }
    c->fd = fd;
    return TGL_OK;
}

void tgl_conn_close(tgl_conn *c)
{
    if (!c)
        return;
    if (c->fd >= 0)
        close(c->fd);
    c->fd = -1;
    c->sent_init = 0;
}

static int send_all(int fd, const uint8_t *p, size_t n, const deadline_t *d)
{
    while (n > 0) {
        ssize_t w;
        int r;
#ifdef MSG_NOSIGNAL
        w = send(fd, p, n, MSG_NOSIGNAL);
#else
        w = send(fd, p, n, 0);
#endif
        if (w > 0) {
            p += w; n -= (size_t)w;
            continue;
        }
        if (w < 0 && errno == EINTR)
            continue;
        if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
            return TGL_ERR_NET;
        r = wait_fd(fd, POLLOUT, d);
        if (r == 0)
            return TGL_ERR_NET;     /* partial send timed out: the stream is no longer consistent */
        if (r < 0)
            return TGL_ERR_NET;
    }
    return TGL_OK;
}

int tgl_conn_send(tgl_conn *c, const uint8_t *p, size_t n, int timeout_ms)
{
    uint8_t *buf;
    size_t hl = 0, words;
    deadline_t d;
    int r;

    if (!c || c->fd < 0 || !p || n == 0 || (n & 3) || n > TGL_MAX_PACKET)
        return TGL_ERR_ARG;
    words = n / 4;
    buf = malloc(n + 5);
    if (!buf)
        return TGL_ERR_MEM;
    if (!c->sent_init)
        buf[hl++] = 0xef;
    if (words < 127) {
        buf[hl++] = (uint8_t)words;
    } else {
        buf[hl++] = 0x7f;
        buf[hl++] = (uint8_t)(words & 0xff);
        buf[hl++] = (uint8_t)((words >> 8) & 0xff);
        buf[hl++] = (uint8_t)((words >> 16) & 0xff);
    }
    memcpy(buf + hl, p, n);
    d = dl_start(timeout_ms);
    r = send_all(c->fd, buf, hl + n, &d);
    tgl_wipe(buf, hl + n);
    free(buf);
    if (r == TGL_OK)
        c->sent_init = 1;
    else
        shutdown(c->fd, SHUT_RDWR);     /* part of a packet may be out: anything sent after it would be read as garbage */
    return r;
}

/* Reads exactly n bytes. first: no byte of the packet has arrived yet. */
static int recv_all(int fd, uint8_t *p, size_t n, const deadline_t *d, int *first, int stall_ms)
{
    while (n > 0) {
        ssize_t r = recv(fd, p, n, 0);
        int w;
        if (r > 0) {
            p += r; n -= (size_t)r;
            *first = 0;
            continue;
        }
        if (r == 0)
            return TGL_ERR_NET;
        if (errno == EINTR)
            continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK)
            return TGL_ERR_NET;
        w = wait_fd(fd, POLLIN, d);
        if (w == 0 && !*first && stall_ms > 0) {
            deadline_t more = dl_start(stall_ms);
            w = wait_fd(fd, POLLIN, &more);
        }
        if (w == 0)
            return *first ? TGL_ERR_TIMEOUT : TGL_ERR_NET;
        if (w < 0)
            return TGL_ERR_NET;
    }
    return TGL_OK;
}

int tgl_conn_recv(tgl_conn *c, uint8_t **out, size_t *n, int timeout_ms)
{
    deadline_t d;
    uint8_t h[4];
    uint8_t *buf;
    size_t words, len;
    int first = 1, r;

    if (!c || c->fd < 0 || !out || !n)
        return TGL_ERR_ARG;
    *out = NULL; *n = 0;
    d = dl_start(timeout_ms);
    r = recv_all(c->fd, h, 1, &d, &first, c->stall_ms);
    if (r != TGL_OK)
        return r;
    if (h[0] == 0x7f) {
        r = recv_all(c->fd, h + 1, 3, &d, &first, c->stall_ms);
        if (r != TGL_OK)
            return r;
        words = (size_t)h[1] | ((size_t)h[2] << 8) | ((size_t)h[3] << 16);
    } else if (h[0] < 0x7f) {
        words = h[0];
    } else {
        return TGL_ERR_PROTO;   /* unsolicited quick ack */
    }
    if (words == 0)
        return TGL_ERR_PROTO;
    len = words * 4;
    if (len > TGL_MAX_PACKET)
        return TGL_ERR_PROTO;
    buf = malloc(len);
    if (!buf)
        return TGL_ERR_MEM;
    r = recv_all(c->fd, buf, len, &d, &first, c->stall_ms);
    if (r != TGL_OK) {
        free(buf);
        return r;
    }
    if (len == 4) {
        c->last_error = (int32_t)((uint32_t)buf[0] | ((uint32_t)buf[1] << 8) |
                                  ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24));
        free(buf);
        return TGL_ERR_TRANSPORT;
    }
    *out = buf;
    *n = len;
    return TGL_OK;
}
