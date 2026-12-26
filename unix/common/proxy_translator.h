#ifndef DROVER_PROXY_TRANSLATOR_H
#define DROVER_PROXY_TRANSLATOR_H

#include "drover_config.h"

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef ssize_t (*DroverRawSendFn)(int fd, const void *buf, size_t len, int flags);
typedef ssize_t (*DroverRawRecvFn)(int fd, void *buf, size_t len, int flags);

typedef enum {
    DROVER_PROXY_PASSTHROUGH = 0,
    DROVER_PROXY_HANDLED = 1,
    DROVER_PROXY_ERROR = 2
} DroverProxySendResult;

bool drover_needs_tcp_first_send_interception(const DroverProxyConfig *proxy);

DroverProxySendResult drover_handle_first_tcp_send(const DroverProxyConfig *proxy, int fd,
                                                   DroverRawSendFn real_send,
                                                   DroverRawRecvFn real_recv,
                                                   const void *buf, size_t len, int flags);

/* Returns true if this recv() was handled by translating the SOCKS5 reply into HTTP 200/502. */
bool drover_try_recv_proxy_reply(int fd, DroverRawRecvFn real_recv,
                                 void *buf, size_t len, int flags, ssize_t *out_res);

#ifdef __cplusplus
}
#endif

#endif /* DROVER_PROXY_TRANSLATOR_H */
