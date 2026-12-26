#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "udp_bypass.h"
#include "drover_log.h"
#include "socket_manager.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#define DROVER_UDP_DISCOVERY_LEN 74
#define DROVER_MAX_PACKET_SIZE 65536

bool drover_is_udp_discovery_header(const void *header4, size_t total_len) {
    if (!header4 || total_len != DROVER_UDP_DISCOVERY_LEN) {
        return false;
    }
    const uint8_t *h = (const uint8_t *)header4;
    return h[0] == 0x00 && h[1] == 0x01 && h[2] == 0x00 && h[3] == 0x46;
}

size_t drover_inspect_iovec_header(const struct iovec *iov, int iovcnt, unsigned char header4[4]) {
    size_t total = 0;
    size_t copied = 0;
    if (!iov || iovcnt <= 0) {
        return 0;
    }
    for (int i = 0; i < iovcnt; ++i) {
        if (!iov[i].iov_base || iov[i].iov_len == 0) {
            continue;
        }
        size_t len = iov[i].iov_len;
        if (copied < 4) {
            size_t need = 4 - copied;
            size_t take = (len < need) ? len : need;
            memcpy(header4 + copied, iov[i].iov_base, take);
            copied += take;
        }
        total += len;
    }
    return total;
}

static void send_udp_chunk(int fd, const void *data, size_t len,
                           const struct sockaddr *dest_addr, socklen_t addrlen,
                           DroverRealSendToFn real_sendto, DroverRealSendFn real_send) {
    if (dest_addr && addrlen > 0 && real_sendto) {
        ssize_t ignored = real_sendto(fd, data, len, 0, dest_addr, addrlen);
        (void)ignored;
    } else if (real_send) {
        ssize_t ignored = real_send(fd, data, len, 0);
        (void)ignored;
    } else if (real_sendto) {
        ssize_t ignored = real_sendto(fd, data, len, 0, NULL, 0);
        (void)ignored;
    }
}

void drover_maybe_do_udp_discovery(const DroverConfig *cfg, const char *lib_dir, int fd,
                                   const void *header4, size_t total_len,
                                   const struct sockaddr *dest_addr, socklen_t addrlen,
                                   DroverRealSendToFn real_sendto,
                                   DroverRealSendFn real_send) {
    if (!drover_is_udp_discovery_header(header4, total_len)) {
        return;
    }

    int saved_errno = errno;

    if (!drover_sm_try_mark_udp_discovery(fd)) {
        errno = saved_errno;
        return;
    }

    /* Re-resolve and re-read drover-packet.bin on every new voice connection
     * (matches upstream behavior: edits take effect without restarting Discord). */
    char packet_path[1024];
    if (drover_config_resolve_packet_path(cfg, lib_dir, packet_path, sizeof(packet_path))) {
        int pfd = open(packet_path, O_RDONLY | O_CLOEXEC);
        if (pfd >= 0) {
            uint8_t buf[DROVER_MAX_PACKET_SIZE];
            size_t total_read = 0;
            while (total_read < sizeof(buf)) {
                ssize_t r = read(pfd, buf + total_read, sizeof(buf) - total_read);
                if (r > 0) {
                    total_read += (size_t)r;
                } else if (r == 0) {
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else {
                    total_read = 0;
                    break;
                }
            }
            close(pfd);
            if (total_read > 0) {
                drover_logf("UDP discovery fd=%d: sending %zu-byte packet from %s",
                            fd, total_read, packet_path);
                send_udp_chunk(fd, buf, total_read, dest_addr, addrlen, real_sendto, real_send);
            }
        }
    }

    /* Built-in 1-byte prelude packets + 50ms sleep (exact upstream Drover behavior) */
    uint8_t p0 = 0x00;
    uint8_t p1 = 0x01;
    send_udp_chunk(fd, &p0, 1, dest_addr, addrlen, real_sendto, real_send);
    send_udp_chunk(fd, &p1, 1, dest_addr, addrlen, real_sendto, real_send);

    struct timespec req = {0, 50 * 1000 * 1000L};
    struct timespec rem = {0, 0};
    while (nanosleep(&req, &rem) == -1 && errno == EINTR) {
        req = rem;
    }

    drover_logf("UDP discovery fd=%d: prelude complete", fd);
    errno = saved_errno;
}
