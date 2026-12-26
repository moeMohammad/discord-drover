#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "socket_manager.h"

#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#define SM_BITSET_MAX_FD 65536
#define SM_BITSET_WORDS (SM_BITSET_MAX_FD / 64)
#define SM_TCP_TTL_MS (30ULL * 1000ULL)
#define SM_UDP_TTL_MS (10ULL * 60ULL * 1000ULL)

static pthread_mutex_t g_sm_mutex = PTHREAD_MUTEX_INITIALIZER;
static DroverSocketItem *g_items = NULL;
static size_t g_count = 0;
static size_t g_cap = 0;
static pthread_once_t g_sm_once = PTHREAD_ONCE_INIT;

static _Atomic uint64_t g_tracked_bits[SM_BITSET_WORDS];
static _Atomic uint64_t g_tcp_bits[SM_BITSET_WORDS];
static _Atomic uint64_t g_fake_proxy_bits[SM_BITSET_WORDS];

static inline void bit_set(_Atomic uint64_t *bits, int fd) {
    if (fd >= 0 && fd < SM_BITSET_MAX_FD) {
        atomic_fetch_or_explicit(&bits[fd >> 6], 1ULL << (fd & 63), memory_order_release);
    }
}

static inline void bit_clear(_Atomic uint64_t *bits, int fd) {
    if (fd >= 0 && fd < SM_BITSET_MAX_FD) {
        atomic_fetch_and_explicit(&bits[fd >> 6], ~(1ULL << (fd & 63)), memory_order_release);
    }
}

static inline bool bit_test(const _Atomic uint64_t *bits, int fd) {
    if (fd < 0) {
        return false;
    }
    if (fd >= SM_BITSET_MAX_FD) {
        return true; /* Conservative fallback for huge fds */
    }
    return (atomic_load_explicit(&bits[fd >> 6], memory_order_acquire) & (1ULL << (fd & 63))) != 0;
}

uint64_t drover_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void sm_atfork_prepare(void) {
    pthread_mutex_lock(&g_sm_mutex);
}

static void sm_atfork_parent(void) {
    pthread_mutex_unlock(&g_sm_mutex);
}

static void sm_atfork_child(void) {
    pthread_mutex_unlock(&g_sm_mutex);
}

static void sm_init_once(void) {
    pthread_atfork(sm_atfork_prepare, sm_atfork_parent, sm_atfork_child);
}

void drover_sm_init(void) {
    pthread_once(&g_sm_once, sm_init_once);
}

void drover_sm_reset(void) {
    drover_sm_init();
    pthread_mutex_lock(&g_sm_mutex);
    for (size_t i = 0; i < g_count; ++i) {
        bit_clear(g_tracked_bits, g_items[i].fd);
        bit_clear(g_tcp_bits, g_items[i].fd);
        bit_clear(g_fake_proxy_bits, g_items[i].fd);
    }
    g_count = 0;
    pthread_mutex_unlock(&g_sm_mutex);
}

static ssize_t find_index_locked(int fd) {
    for (size_t i = 0; i < g_count; ++i) {
        if (g_items[i].fd == fd) {
            return (ssize_t)i;
        }
    }
    return -1;
}

static void delete_index_locked(size_t idx) {
    int fd = g_items[idx].fd;
    bit_clear(g_tracked_bits, fd);
    bit_clear(g_tcp_bits, fd);
    bit_clear(g_fake_proxy_bits, fd);
    if (idx + 1 < g_count) {
        g_items[idx] = g_items[g_count - 1];
    }
    g_count--;
}

static void collect_garbage_locked(uint64_t now) {
    size_t i = g_count;
    while (i > 0) {
        i--;
        uint64_t ttl = g_items[i].is_udp ? SM_UDP_TTL_MS : SM_TCP_TTL_MS;
        if (now > g_items[i].created_ms && (now - g_items[i].created_ms) > ttl) {
            delete_index_locked(i);
        }
    }
}

static int strip_sock_type_flags(int sock_type) {
#ifdef SOCK_NONBLOCK
    sock_type &= ~SOCK_NONBLOCK;
#endif
#ifdef SOCK_CLOEXEC
    sock_type &= ~SOCK_CLOEXEC;
#endif
    return sock_type;
}

static ssize_t upsert_locked(int fd, bool is_tcp, bool is_udp, uint64_t now) {
    ssize_t idx = find_index_locked(fd);
    if (idx < 0) {
        if (g_count == g_cap) {
            size_t new_cap = (g_cap == 0) ? 64 : (g_cap * 2);
            DroverSocketItem *grown =
                (DroverSocketItem *)realloc(g_items, new_cap * sizeof(DroverSocketItem));
            if (!grown) {
                return -1;
            }
            g_items = grown;
            g_cap = new_cap;
        }
        idx = (ssize_t)g_count++;
    }

    DroverSocketItem *it = &g_items[idx];
    memset(it, 0, sizeof(*it));
    it->fd = fd;
    it->is_tcp = is_tcp;
    it->is_udp = is_udp;
    it->created_ms = now;

    bit_set(g_tracked_bits, fd);
    if (is_tcp) {
        bit_set(g_tcp_bits, fd);
    } else {
        bit_clear(g_tcp_bits, fd);
    }
    bit_clear(g_fake_proxy_bits, fd);
    return idx;
}

void drover_sm_add(int fd, int sock_type, int sock_protocol) {
    if (fd < 0) {
        return;
    }
    int base_type = strip_sock_type_flags(sock_type);
    bool is_tcp = (base_type == SOCK_STREAM) &&
                  (sock_protocol == IPPROTO_TCP || sock_protocol == 0);
    bool is_udp = (base_type == SOCK_DGRAM) &&
                  (sock_protocol == IPPROTO_UDP || sock_protocol == 0);
    if (!is_tcp && !is_udp) {
        /* Still clear stale tracking if an fd was reused as non-TCP/UDP */
        if (bit_test(g_tracked_bits, fd)) {
            drover_sm_remove(fd);
        }
        return;
    }

    drover_sm_init();
    uint64_t now = drover_now_ms();
    pthread_mutex_lock(&g_sm_mutex);
    collect_garbage_locked(now);
    upsert_locked(fd, is_tcp, is_udp, now);
    pthread_mutex_unlock(&g_sm_mutex);
}

void drover_sm_remove(int fd) {
    if (fd < 0 || !bit_test(g_tracked_bits, fd)) {
        return;
    }
    drover_sm_init();
    pthread_mutex_lock(&g_sm_mutex);
    ssize_t idx = find_index_locked(fd);
    if (idx >= 0) {
        delete_index_locked((size_t)idx);
    } else {
        bit_clear(g_tracked_bits, fd);
        bit_clear(g_tcp_bits, fd);
        bit_clear(g_fake_proxy_bits, fd);
    }
    pthread_mutex_unlock(&g_sm_mutex);
}

bool drover_sm_fast_is_tracked(int fd) {
    return bit_test(g_tracked_bits, fd);
}

bool drover_sm_fast_is_tcp(int fd) {
    return bit_test(g_tcp_bits, fd);
}

bool drover_sm_fast_is_fake_proxy(int fd) {
    return bit_test(g_fake_proxy_bits, fd);
}

bool drover_sm_take_first_send(int fd, DroverSocketItem *out_item) {
    if (fd < 0 || !bit_test(g_tcp_bits, fd)) {
        return false;
    }
    drover_sm_init();
    bool res = false;
    pthread_mutex_lock(&g_sm_mutex);
    ssize_t idx = find_index_locked(fd);
    if (idx >= 0 && !g_items[idx].has_sent) {
        g_items[idx].has_sent = true;
        if (out_item) {
            *out_item = g_items[idx];
        }
        res = true;
    }
    pthread_mutex_unlock(&g_sm_mutex);
    return res;
}

static bool probe_fd_is_udp(int fd) {
    int saved_errno = errno;
    int so_type = 0;
    socklen_t len = sizeof(so_type);
    bool is_udp = false;
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &so_type, &len) == 0 && so_type == SOCK_DGRAM) {
        /* Exclude AF_UNIX datagram sockets — only IPv4/IPv6 UDP sockets */
        struct sockaddr_storage ss;
        socklen_t slen = sizeof(ss);
        if (getsockname(fd, (struct sockaddr *)&ss, &slen) == 0) {
            is_udp = (ss.ss_family == AF_INET || ss.ss_family == AF_INET6);
        } else {
            /* Unbound UDP socket before first sendto may still be AF_INET/AF_INET6 */
            is_udp = true;
        }
    }
    errno = saved_errno;
    return is_udp;
}

bool drover_sm_is_udp(int fd) {
    if (fd < 0) {
        return false;
    }
    drover_sm_init();
    pthread_mutex_lock(&g_sm_mutex);
    ssize_t idx = find_index_locked(fd);
    if (idx >= 0) {
        bool res = g_items[idx].is_udp;
        pthread_mutex_unlock(&g_sm_mutex);
        return res;
    }
    pthread_mutex_unlock(&g_sm_mutex);
    return probe_fd_is_udp(fd);
}

bool drover_sm_try_mark_udp_discovery(int fd) {
    if (fd < 0) {
        return false;
    }
    drover_sm_init();
    pthread_mutex_lock(&g_sm_mutex);
    ssize_t idx = find_index_locked(fd);
    if (idx < 0) {
        pthread_mutex_unlock(&g_sm_mutex);
        if (!probe_fd_is_udp(fd)) {
            return false;
        }
        uint64_t now = drover_now_ms();
        pthread_mutex_lock(&g_sm_mutex);
        idx = find_index_locked(fd);
        if (idx < 0) {
            idx = upsert_locked(fd, false, true, now);
        }
    }

    bool res = false;
    if (idx >= 0 && g_items[idx].is_udp && !g_items[idx].udp_discovery_done) {
        g_items[idx].udp_discovery_done = true;
        g_items[idx].created_ms = drover_now_ms();
        res = true;
    }
    pthread_mutex_unlock(&g_sm_mutex);
    return res;
}

void drover_sm_set_fake_http_proxy(int fd) {
    if (fd < 0) {
        return;
    }
    drover_sm_init();
    pthread_mutex_lock(&g_sm_mutex);
    ssize_t idx = find_index_locked(fd);
    if (idx >= 0) {
        g_items[idx].fake_http_proxy = true;
        g_items[idx].proxy_reply_len = 0;
        g_items[idx].created_ms = drover_now_ms();
        bit_set(g_fake_proxy_bits, fd);
    }
    pthread_mutex_unlock(&g_sm_mutex);
}

bool drover_sm_get_proxy_reply(int fd, char *out_buf, size_t out_cap, size_t *out_len) {
    if (fd < 0 || !bit_test(g_fake_proxy_bits, fd)) {
        return false;
    }
    drover_sm_init();
    bool res = false;
    pthread_mutex_lock(&g_sm_mutex);
    ssize_t idx = find_index_locked(fd);
    if (idx >= 0 && g_items[idx].fake_http_proxy) {
        size_t n = g_items[idx].proxy_reply_len;
        if (out_buf && out_cap > 0 && n > 0) {
            size_t copy_n = (n < out_cap) ? n : out_cap;
            memcpy(out_buf, g_items[idx].proxy_reply, copy_n);
        }
        if (out_len) {
            *out_len = n;
        }
        res = true;
    }
    pthread_mutex_unlock(&g_sm_mutex);
    return res;
}

void drover_sm_set_proxy_reply_pending(int fd, const char *data, size_t len) {
    if (fd < 0) {
        return;
    }
    drover_sm_init();
    pthread_mutex_lock(&g_sm_mutex);
    ssize_t idx = find_index_locked(fd);
    if (idx >= 0) {
        if (data && len > 0) {
            size_t copy_n = (len < DROVER_PROXY_REPLY_CAP) ? len : DROVER_PROXY_REPLY_CAP;
            memcpy(g_items[idx].proxy_reply, data, copy_n);
            g_items[idx].proxy_reply_len = copy_n;
            g_items[idx].fake_http_proxy = true;
            g_items[idx].created_ms = drover_now_ms();
            bit_set(g_fake_proxy_bits, fd);
        } else {
            g_items[idx].proxy_reply_len = 0;
            g_items[idx].fake_http_proxy = false;
            bit_clear(g_fake_proxy_bits, fd);
        }
    }
    pthread_mutex_unlock(&g_sm_mutex);
}
