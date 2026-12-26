#ifndef DROVER_SOCKET_MANAGER_H
#define DROVER_SOCKET_MANAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DROVER_PROXY_REPLY_CAP 128

typedef struct {
    int fd;
    bool is_tcp;
    bool is_udp;
    bool has_sent;
    bool udp_discovery_done;
    bool fake_http_proxy;
    char proxy_reply[DROVER_PROXY_REPLY_CAP];
    size_t proxy_reply_len;
    uint64_t created_ms;
} DroverSocketItem;

/* Initialize global socket manager (and pthread_atfork safety). Idempotent. */
void drover_sm_init(void);

/* Reset all tracked sockets (primarily for unit tests). */
void drover_sm_reset(void);

/* Track a newly created socket fd (resets any stale record for recycled fd). */
void drover_sm_add(int fd, int sock_type, int sock_protocol);

/* Remove fd from tracking (called on close/dup2 overwrite). */
void drover_sm_remove(int fd);

/* Fast lock-free checks for hot paths (read/write/close). */
bool drover_sm_fast_is_tracked(int fd);
bool drover_sm_fast_is_tcp(int fd);
bool drover_sm_fast_is_fake_proxy(int fd);

/* Atomically test-and-set has_sent for fd. Returns true once on first send. */
bool drover_sm_take_first_send(int fd, DroverSocketItem *out_item);

/* Mark UDP discovery done once per UDP fd. Lazily checks SO_TYPE if untracked. */
bool drover_sm_try_mark_udp_discovery(int fd);

/* Check if fd is a UDP socket (tracked or lazily verified via SO_TYPE). */
bool drover_sm_is_udp(int fd);

/* Mark fd as awaiting SOCKS5 -> HTTP 200 synthetic reply translation. */
void drover_sm_set_fake_http_proxy(int fd);

/* Copy pending synthetic reply for fd. Returns false if not in fake_http_proxy state. */
bool drover_sm_get_proxy_reply(int fd, char *out_buf, size_t out_cap, size_t *out_len);

/* Update pending synthetic reply. Setting len == 0 clears fake_http_proxy state. */
void drover_sm_set_proxy_reply_pending(int fd, const char *data, size_t len);

/* Monotonic timestamp in milliseconds. */
uint64_t drover_now_ms(void);

#ifdef __cplusplus
}
#endif

#endif /* DROVER_SOCKET_MANAGER_H */
