#ifndef DROVER_UDP_BYPASS_H
#define DROVER_UDP_BYPASS_H

#include "drover_config.h"

#include <stdbool.h>
#include <stddef.h>
#include <sys/socket.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef ssize_t (*DroverRealSendToFn)(int fd, const void *buf, size_t len, int flags,
                                      const struct sockaddr *dest_addr, socklen_t addrlen);
typedef ssize_t (*DroverRealSendFn)(int fd, const void *buf, size_t len, int flags);

/* Check if the 4-byte header matches Discord's 74-byte Voice IP Discovery packet. */
bool drover_is_udp_discovery_header(const void *header4, size_t total_len);

/* Execute the Drover UDP prelude (optional drover-packet.bin + 0x00 + 0x01 + 50ms sleep)
 * once per UDP socket when an outgoing 74-byte 0x00010046 packet is detected. */
void drover_maybe_do_udp_discovery(const DroverConfig *cfg, const char *lib_dir, int fd,
                                   const void *header4, size_t total_len,
                                   const struct sockaddr *dest_addr, socklen_t addrlen,
                                   DroverRealSendToFn real_sendto,
                                   DroverRealSendFn real_send);

/* Helper for sendmsg(): compute total iov length and extract first 4 bytes safely across iovecs. */
size_t drover_inspect_iovec_header(const struct iovec *iov, int iovcnt, unsigned char header4[4]);

#ifdef __cplusplus
}
#endif

#endif /* DROVER_UDP_BYPASS_H */
