#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "proxy_translator.h"
#include "drover_log.h"
#include "socket_manager.h"

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#define SYNC_TIMEOUT_MS 10000ULL

static const char CONNECT_PREFIX[] = "CONNECT ";
static const char HTTP_ESTABLISHED_RESP[] = "HTTP/1.1 200 Connection Established\r\n\r\n";
static const char HTTP_BAD_GATEWAY_RESP[] = "HTTP/1.1 502 Bad Gateway\r\n\r\n";

bool drover_needs_tcp_first_send_interception(const DroverProxyConfig *proxy) {
    return proxy && proxy->is_specified &&
           (proxy->is_socks5 || (proxy->is_http && proxy->is_auth));
}

static bool wait_socket_event(int fd, short events, uint64_t deadline_ms) {
    for (;;) {
        uint64_t now = drover_now_ms();
        if (now >= deadline_ms) {
            errno = ETIMEDOUT;
            return false;
        }
        int timeout = (int)(deadline_ms - now);
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;

        int rc = poll(&pfd, 1, timeout);
        if (rc > 0) {
            return true;
        }
        if (rc == 0) {
            errno = ETIMEDOUT;
            return false;
        }
        if (errno != EINTR) {
            return false;
        }
    }
}

static bool send_whole_sync(int fd, DroverRawSendFn real_send, const uint8_t *data, size_t len,
                            int flags, uint64_t deadline_ms) {
    size_t sent = 0;
    int send_flags = flags;
#ifdef MSG_NOSIGNAL
    send_flags |= MSG_NOSIGNAL;
#endif
    while (sent < len) {
        ssize_t rc = real_send(fd, data + sent, len - sent, send_flags);
        if (rc > 0) {
            sent += (size_t)rc;
            continue;
        }
        if (rc == 0) {
            errno = ECONNABORTED;
            return false;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!wait_socket_event(fd, POLLOUT, deadline_ms)) {
                errno = ECONNABORTED;
                return false;
            }
            continue;
        }
        return false;
    }
    return true;
}

static bool recv_exact_sync(int fd, DroverRawRecvFn real_recv, uint8_t *buf, size_t want_len,
                            uint64_t deadline_ms, int flags) {
    size_t got = 0;
    while (got < want_len) {
        if (!wait_socket_event(fd, POLLIN, deadline_ms)) {
            return false;
        }
        ssize_t rc = real_recv(fd, buf + got, want_len - got, flags);
        if (rc > 0) {
            got += (size_t)rc;
            continue;
        }
        if (rc == 0) {
            errno = ECONNRESET;
            return false;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            continue;
        }
        return false;
    }
    return true;
}

static bool has_proxy_auth_header_ci(const char *req, size_t len) {
    static const char NEEDLE[] = "\r\nproxy-authorization:";
    const size_t nlen = sizeof(NEEDLE) - 1;
    if (len < nlen) {
        return false;
    }
    for (size_t i = 0; i + nlen <= len; ++i) {
        size_t j = 0;
        while (j < nlen && tolower((unsigned char)req[i + j]) == NEEDLE[j]) {
            j++;
        }
        if (j == nlen) {
            return true;
        }
    }
    return false;
}

static bool parse_connect_target(const char *req, size_t len, char *out_host, size_t out_host_cap,
                                 uint16_t *out_port) {
    const size_t pfx_len = sizeof(CONNECT_PREFIX) - 1;
    if (len <= pfx_len || memcmp(req, CONNECT_PREFIX, pfx_len) != 0) {
        return false;
    }

    const char *start = req + pfx_len;
    const char *end = memchr(start, ' ', len - pfx_len);
    if (!end || end <= start) {
        return false;
    }

    const char *host_start = start;
    const char *host_end = NULL;
    const char *port_start = NULL;

    if (*host_start == '[') {
        const char *rb = memchr(host_start, ']', (size_t)(end - host_start));
        if (!rb || rb + 1 >= end || rb[1] != ':') {
            return false;
        }
        host_start++;
        host_end = rb;
        port_start = rb + 2;
    } else {
        const char *colon = NULL;
        for (const char *p = end - 1; p >= host_start; --p) {
            if (*p == ':') {
                colon = p;
                break;
            }
        }
        if (!colon || colon == host_start || colon + 1 >= end) {
            return false;
        }
        host_end = colon;
        port_start = colon + 1;
    }

    size_t hlen = (size_t)(host_end - host_start);
    if (hlen == 0 || hlen > 255 || hlen >= out_host_cap) {
        return false;
    }
    for (size_t i = 0; i < hlen; ++i) {
        if (isspace((unsigned char)host_start[i])) {
            return false;
        }
    }

    size_t plen = (size_t)(end - port_start);
    if (plen == 0 || plen > 5) {
        return false;
    }
    uint32_t port_val = 0;
    for (size_t i = 0; i < plen; ++i) {
        if (!isdigit((unsigned char)port_start[i])) {
            return false;
        }
        port_val = port_val * 10U + (uint32_t)(port_start[i] - '0');
    }
    if (port_val < 1 || port_val > 65535) {
        return false;
    }

    memcpy(out_host, host_start, hlen);
    out_host[hlen] = '\0';
    *out_port = (uint16_t)port_val;
    return true;
}

static DroverProxySendResult convert_http_to_socks5(const DroverProxyConfig *proxy, int fd,
                                                    DroverRawSendFn real_send,
                                                    DroverRawRecvFn real_recv,
                                                    const char *req, size_t len, int flags) {
    char host[256];
    uint16_t port = 0;
    if (!parse_connect_target(req, len, host, sizeof(host), &port)) {
        return DROVER_PROXY_PASSTHROUGH;
    }

    uint64_t deadline = drover_now_ms() + SYNC_TIMEOUT_MS;
    uint8_t greeting[4];
    size_t greeting_len = 0;
    if (proxy->is_auth && strlen(proxy->login) <= 255 && strlen(proxy->password) <= 255) {
        greeting[0] = 0x05;
        greeting[1] = 0x02;
        greeting[2] = 0x00;
        greeting[3] = 0x02;
        greeting_len = 4;
    } else {
        greeting[0] = 0x05;
        greeting[1] = 0x01;
        greeting[2] = 0x00;
        greeting_len = 3;
    }

    uint8_t method_reply[2];
    if (!send_whole_sync(fd, real_send, greeting, greeting_len, flags, deadline) ||
        !recv_exact_sync(fd, real_recv, method_reply, 2, deadline, 0)) {
        return DROVER_PROXY_ERROR;
    }
    if (method_reply[0] != 0x05) {
        errno = ECONNREFUSED;
        return DROVER_PROXY_ERROR;
    }

    if (method_reply[1] == 0x02 && proxy->is_auth) {
        size_t ulen = strlen(proxy->login);
        size_t plen = strlen(proxy->password);
        uint8_t auth_pkt[515];
        size_t pos = 0;
        auth_pkt[pos++] = 0x01;
        auth_pkt[pos++] = (uint8_t)ulen;
        memcpy(auth_pkt + pos, proxy->login, ulen);
        pos += ulen;
        auth_pkt[pos++] = (uint8_t)plen;
        memcpy(auth_pkt + pos, proxy->password, plen);
        pos += plen;

        uint8_t auth_reply[2];
        if (!send_whole_sync(fd, real_send, auth_pkt, pos, flags, deadline) ||
            !recv_exact_sync(fd, real_recv, auth_reply, 2, deadline, 0)) {
            return DROVER_PROXY_ERROR;
        }
        if (auth_reply[1] != 0x00) {
            errno = ECONNREFUSED;
            return DROVER_PROXY_ERROR;
        }
    } else if (method_reply[1] != 0x00) {
        errno = ECONNREFUSED;
        return DROVER_PROXY_ERROR;
    }

    size_t hlen = strlen(host);
    uint8_t req_pkt[4 + 1 + 255 + 2];
    size_t rpos = 0;
    req_pkt[rpos++] = 0x05;
    req_pkt[rpos++] = 0x01; /* CONNECT */
    req_pkt[rpos++] = 0x00;
    req_pkt[rpos++] = 0x03; /* DOMAINNAME */
    req_pkt[rpos++] = (uint8_t)hlen;
    memcpy(req_pkt + rpos, host, hlen);
    rpos += hlen;
    req_pkt[rpos++] = (uint8_t)(port >> 8);
    req_pkt[rpos++] = (uint8_t)(port & 0xFF);

    if (!send_whole_sync(fd, real_send, req_pkt, rpos, flags, deadline)) {
        return DROVER_PROXY_ERROR;
    }

    drover_sm_set_fake_http_proxy(fd);
    drover_logf("TCP fd=%d: translated HTTP CONNECT %s:%u -> SOCKS5", fd, host, (unsigned)port);
    return DROVER_PROXY_HANDLED;
}

static DroverProxySendResult send_connect_with_basic_auth(const DroverProxyConfig *proxy, int fd,
                                                          DroverRawSendFn real_send,
                                                          const char *req, size_t len, int flags) {
    if (proxy->basic_auth_hdr[0] == '\0' || has_proxy_auth_header_ci(req, len)) {
        return DROVER_PROXY_PASSTHROUGH;
    }

    const char *first_crlf = NULL;
    for (size_t i = 0; i + 1 < len; ++i) {
        if (req[i] == '\r' && req[i + 1] == '\n') {
            first_crlf = req + i;
            break;
        }
    }
    if (!first_crlf) {
        return DROVER_PROXY_PASSTHROUGH;
    }

    size_t head_len = (size_t)(first_crlf - req) + 2;
    size_t hdr_len = strlen(proxy->basic_auth_hdr);
    size_t tail_len = len - head_len;
    size_t total_len = head_len + hdr_len + 2 + tail_len;

    uint8_t stack_buf[4096];
    uint8_t *out = stack_buf;
    bool heap_alloc = false;
    if (total_len > sizeof(stack_buf)) {
        out = (uint8_t *)malloc(total_len);
        if (!out) {
            errno = ENOMEM;
            return DROVER_PROXY_ERROR;
        }
        heap_alloc = true;
    }

    size_t pos = 0;
    memcpy(out + pos, req, head_len);
    pos += head_len;
    memcpy(out + pos, proxy->basic_auth_hdr, hdr_len);
    pos += hdr_len;
    out[pos++] = '\r';
    out[pos++] = '\n';
    memcpy(out + pos, req + head_len, tail_len);

    uint64_t deadline = drover_now_ms() + SYNC_TIMEOUT_MS;
    bool ok = send_whole_sync(fd, real_send, out, total_len, flags, deadline);
    int saved_errno = errno;
    if (heap_alloc) {
        free(out);
    }
    errno = saved_errno;
    if (!ok) {
        return DROVER_PROXY_ERROR;
    }
    drover_logf("TCP fd=%d: injected HTTP Proxy-Authorization header", fd);
    return DROVER_PROXY_HANDLED;
}

DroverProxySendResult drover_handle_first_tcp_send(const DroverProxyConfig *proxy, int fd,
                                                   DroverRawSendFn real_send,
                                                   DroverRawRecvFn real_recv,
                                                   const void *buf, size_t len, int flags) {
    if (!proxy || !buf || len < 12) {
        return DROVER_PROXY_PASSTHROUGH;
    }
    if (memcmp(buf, CONNECT_PREFIX, sizeof(CONNECT_PREFIX) - 1) != 0) {
        return DROVER_PROXY_PASSTHROUGH;
    }
    if (proxy->is_socks5) {
        return convert_http_to_socks5(proxy, fd, real_send, real_recv, (const char *)buf, len, flags);
    }
    if (proxy->is_http && proxy->is_auth) {
        return send_connect_with_basic_auth(proxy, fd, real_send, (const char *)buf, len, flags);
    }
    return DROVER_PROXY_PASSTHROUGH;
}

static bool read_socks5_reply(int fd, DroverRawRecvFn real_recv, char *out_http, size_t out_cap,
                              size_t *out_len) {
    uint8_t work[264];
    size_t have = 0;
    uint64_t deadline = drover_now_ms() + SYNC_TIMEOUT_MS;

    if (!recv_exact_sync(fd, real_recv, work, 4, deadline, 0)) {
        return false;
    }
    have = 4;

    size_t reply_len = 0;
    switch (work[3]) {
        case 0x01:
            reply_len = 10; /* IPv4: 4 + 4 + 2 */
            break;
        case 0x04:
            reply_len = 22; /* IPv6: 4 + 16 + 2 */
            break;
        case 0x03:
            if (!recv_exact_sync(fd, real_recv, work + have, 1, deadline, 0)) {
                return false;
            }
            have = 5;
            reply_len = 7 + (size_t)work[4]; /* Domain: 4 + 1 + len + 2 */
            break;
        default:
            errno = ECONNRESET;
            return false;
    }

    if (reply_len > sizeof(work)) {
        errno = ECONNRESET;
        return false;
    }

    /* Read all but the final byte, then peek the final byte so the socket stays
     * readable for epoll/kqueue/select until the synthetic HTTP reply is fully read. */
    if (reply_len - 1 > have) {
        if (!recv_exact_sync(fd, real_recv, work + have, (reply_len - 1) - have, deadline, 0)) {
            return false;
        }
    }
    if (!recv_exact_sync(fd, real_recv, work + (reply_len - 1), 1, deadline, MSG_PEEK)) {
        return false;
    }

    const char *resp = (work[1] == 0x00 && work[2] == 0x00)
                           ? HTTP_ESTABLISHED_RESP
                           : HTTP_BAD_GATEWAY_RESP;
    size_t rlen = strlen(resp);
    if (rlen > out_cap) {
        rlen = out_cap;
    }
    memcpy(out_http, resp, rlen);
    *out_len = rlen;
    return true;
}

bool drover_try_recv_proxy_reply(int fd, DroverRawRecvFn real_recv,
                                 void *buf, size_t len, int flags, ssize_t *out_res) {
    if (!buf || len == 0 || !out_res) {
        return false;
    }

    char pending[DROVER_PROXY_REPLY_CAP];
    size_t pending_len = 0;
    if (!drover_sm_get_proxy_reply(fd, pending, sizeof(pending), &pending_len)) {
        return false;
    }

    /* Peek 1 byte first to preserve non-blocking EAGAIN, EOF, and readiness semantics */
    uint8_t b = 0;
    ssize_t peek_rc = real_recv(fd, &b, 1, MSG_PEEK);
    if (peek_rc <= 0) {
        *out_res = peek_rc;
        return true;
    }

    bool ok = true;
    if (pending_len == 0) {
        if (b != 0x05) {
            drover_sm_set_proxy_reply_pending(fd, NULL, 0);
            return false;
        }
        ok = read_socks5_reply(fd, real_recv, pending, sizeof(pending), &pending_len);
    }

    if (ok) {
        size_t take = (pending_len < len) ? pending_len : len;
        memcpy(buf, pending, take);
        *out_res = (ssize_t)take;

        if ((flags & MSG_PEEK) == 0) {
            size_t rem = pending_len - take;
            if (rem > 0) {
                memmove(pending, pending + take, rem);
                pending_len = rem;
            } else {
                pending_len = 0;
                /* Drain the last peeked SOCKS5 byte */
                ssize_t drain_rc = real_recv(fd, &b, 1, 0);
                if (drain_rc == 0) {
                    errno = ECONNRESET;
                    ok = false;
                } else if (drain_rc != 1) {
                    ok = false;
                }
            }
        }
    }

    if (ok) {
        drover_sm_set_proxy_reply_pending(fd, pending_len > 0 ? pending : NULL, pending_len);
    } else {
        int saved_errno = errno;
        drover_sm_set_proxy_reply_pending(fd, NULL, 0);
        errno = saved_errno;
        *out_res = -1;
    }
    return true;
}
