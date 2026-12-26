#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "../common/drover_config.h"
#include "../common/drover_log.h"
#include "../common/env_helper.h"
#include "../common/process_filter.h"
#include "../common/proxy_translator.h"
#include "../common/socket_manager.h"
#include "../common/udp_bypass.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

typedef int (*fn_socket_t)(int, int, int);
typedef int (*fn_close_t)(int);
typedef int (*fn_dup2_t)(int, int);
typedef int (*fn_dup3_t)(int, int, int);
typedef ssize_t (*fn_send_t)(int, const void *, size_t, int);
typedef ssize_t (*fn_sendto_t)(int, const void *, size_t, int, const struct sockaddr *, socklen_t);
typedef ssize_t (*fn_sendmsg_t)(int, const struct msghdr *, int);
typedef int (*fn_sendmmsg_t)(int, struct mmsghdr *, unsigned int, int);
typedef ssize_t (*fn_recv_t)(int, void *, size_t, int);
typedef ssize_t (*fn_recvmsg_t)(int, struct msghdr *, int);
typedef ssize_t (*fn_write_t)(int, const void *, size_t);
typedef ssize_t (*fn_writev_t)(int, const struct iovec *, int);
typedef ssize_t (*fn_read_t)(int, void *, size_t);
typedef ssize_t (*fn_readv_t)(int, const struct iovec *, int);
typedef char *(*fn_getenv_t)(const char *);
typedef char *(*fn_secure_getenv_t)(const char *);
typedef int (*fn_execve_t)(const char *, char *const[], char *const[]);
typedef int (*fn_posix_spawn_t)(pid_t *, const char *, const posix_spawn_file_actions_t *,
                                const posix_spawnattr_t *, char *const[], char *const[]);
typedef int (*fn_posix_spawnp_t)(pid_t *, const char *, const posix_spawn_file_actions_t *,
                                 const posix_spawnattr_t *, char *const[], char *const[]);

static fn_socket_t real_socket = NULL;
static fn_close_t real_close = NULL;
static fn_dup2_t real_dup2 = NULL;
static fn_dup3_t real_dup3 = NULL;
static fn_send_t real_send = NULL;
static fn_sendto_t real_sendto = NULL;
static fn_sendmsg_t real_sendmsg = NULL;
static fn_sendmmsg_t real_sendmmsg = NULL;
static fn_recv_t real_recv = NULL;
static fn_recvmsg_t real_recvmsg = NULL;
static fn_write_t real_write = NULL;
static fn_writev_t real_writev = NULL;
static fn_read_t real_read = NULL;
static fn_readv_t real_readv = NULL;
static fn_getenv_t real_getenv = NULL;
static fn_secure_getenv_t real_secure_getenv = NULL;
static fn_execve_t real_execve = NULL;
static fn_posix_spawn_t real_posix_spawn = NULL;
static fn_posix_spawnp_t real_posix_spawnp = NULL;

static pthread_once_t g_syms_once = PTHREAD_ONCE_INIT;
static bool g_hooks_active = false;
static bool g_needs_tcp_intercept = false;
static DroverConfig g_config;
static char g_lib_path[1024];
static char g_lib_dir[1024];

static void resolve_symbols_once(void) {
    real_socket = (fn_socket_t)dlsym(RTLD_NEXT, "socket");
    real_close = (fn_close_t)dlsym(RTLD_NEXT, "close");
    real_dup2 = (fn_dup2_t)dlsym(RTLD_NEXT, "dup2");
    real_dup3 = (fn_dup3_t)dlsym(RTLD_NEXT, "dup3");
    real_send = (fn_send_t)dlsym(RTLD_NEXT, "send");
    real_sendto = (fn_sendto_t)dlsym(RTLD_NEXT, "sendto");
    real_sendmsg = (fn_sendmsg_t)dlsym(RTLD_NEXT, "sendmsg");
    real_sendmmsg = (fn_sendmmsg_t)dlsym(RTLD_NEXT, "sendmmsg");
    real_recv = (fn_recv_t)dlsym(RTLD_NEXT, "recv");
    real_recvmsg = (fn_recvmsg_t)dlsym(RTLD_NEXT, "recvmsg");
    real_write = (fn_write_t)dlsym(RTLD_NEXT, "write");
    real_writev = (fn_writev_t)dlsym(RTLD_NEXT, "writev");
    real_read = (fn_read_t)dlsym(RTLD_NEXT, "read");
    real_readv = (fn_readv_t)dlsym(RTLD_NEXT, "readv");
    real_getenv = (fn_getenv_t)dlsym(RTLD_NEXT, "getenv");
    real_secure_getenv = (fn_secure_getenv_t)dlsym(RTLD_NEXT, "secure_getenv");
    real_execve = (fn_execve_t)dlsym(RTLD_NEXT, "execve");
    real_posix_spawn = (fn_posix_spawn_t)dlsym(RTLD_NEXT, "posix_spawn");
    real_posix_spawnp = (fn_posix_spawnp_t)dlsym(RTLD_NEXT, "posix_spawnp");
}

static inline void ensure_syms(void) {
    pthread_once(&g_syms_once, resolve_symbols_once);
}

static void detect_lib_location(void) {
    Dl_info info;
    if (dladdr((const void *)detect_lib_location, &info) != 0 && info.dli_fname) {
        snprintf(g_lib_path, sizeof(g_lib_path), "%s", info.dli_fname);
        const char *slash = strrchr(g_lib_path, '/');
        if (slash) {
            size_t len = (size_t)(slash - g_lib_path);
            if (len >= sizeof(g_lib_dir)) {
                len = sizeof(g_lib_dir) - 1;
            }
            memcpy(g_lib_dir, g_lib_path, len);
            g_lib_dir[len] = '\0';
        }
    }
}

__attribute__((constructor))
static void drover_linux_init(void) {
    ensure_syms();
    drover_sm_init();
    drover_log_init();
    detect_lib_location();

    char exe_path[1024];
    ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (n > 0) {
        exe_path[n] = '\0';
    } else {
        exe_path[0] = '\0';
    }

    if (!drover_is_discord_process_path(exe_path)) {
        g_hooks_active = false;
        return;
    }

    drover_config_load_default(&g_config, g_lib_dir);
    g_needs_tcp_intercept = drover_needs_tcp_first_send_interception(&g_config.proxy);
    g_hooks_active = true;

    drover_logf("active in %s (config=%s, mode=%s, proxy=%s, packet=%s)",
                exe_path[0] ? exe_path : "<unknown>",
                g_config.config_path[0] ? g_config.config_path : "<default/direct>",
                g_config.proxy.is_specified ? g_config.proxy.prot : "direct",
                g_config.proxy.is_specified ? g_config.proxy.chrome_proxy : "<none>",
                g_config.packet_path[0] ? g_config.packet_path : "<none>");
}

/* Gather an iovec array into a contiguous buffer for first-send TCP CONNECT inspection. */
static uint8_t *gather_iovec(const struct iovec *iov, int iovcnt, size_t *out_total) {
    size_t total = 0;
    for (int i = 0; i < iovcnt; ++i) {
        if (iov[i].iov_base && iov[i].iov_len > 0) {
            total += iov[i].iov_len;
        }
    }
    *out_total = total;
    if (total == 0) {
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) {
        return NULL;
    }
    size_t off = 0;
    for (int i = 0; i < iovcnt; ++i) {
        if (iov[i].iov_base && iov[i].iov_len > 0) {
            memcpy(buf + off, iov[i].iov_base, iov[i].iov_len);
            off += iov[i].iov_len;
        }
    }
    return buf;
}

static char *spoof_proxy_env(const char *name) {
    if (!g_hooks_active || !g_config.proxy.is_specified || !name) {
        return NULL;
    }
    if (strcasecmp(name, "http_proxy") == 0 || strcasecmp(name, "https_proxy") == 0) {
        return g_config.proxy.http_env;
    }
    return NULL;
}

static bool suppress_proxy_env(const char *name) {
    if (!g_hooks_active || !g_config.proxy.is_specified || !name) {
        return false;
    }
    return strcasecmp(name, "no_proxy") == 0 || strcasecmp(name, "all_proxy") == 0;
}

int socket(int domain, int type, int protocol) {
    ensure_syms();
    int fd = real_socket(domain, type, protocol);
    if (g_hooks_active && fd >= 0 && (domain == AF_INET || domain == AF_INET6)) {
        drover_sm_add(fd, type, protocol);
    }
    return fd;
}

int close(int fd) {
    ensure_syms();
    if (g_hooks_active && drover_sm_fast_is_tracked(fd)) {
        drover_sm_remove(fd);
    }
    return real_close(fd);
}

int dup2(int oldfd, int newfd) {
    ensure_syms();
    if (g_hooks_active && oldfd != newfd && drover_sm_fast_is_tracked(newfd)) {
        drover_sm_remove(newfd);
    }
    return real_dup2(oldfd, newfd);
}

int dup3(int oldfd, int newfd, int flags) {
    ensure_syms();
    if (g_hooks_active && oldfd != newfd && drover_sm_fast_is_tracked(newfd)) {
        drover_sm_remove(newfd);
    }
    return real_dup3(oldfd, newfd, flags);
}

ssize_t sendto(int fd, const void *buf, size_t len, int flags,
               const struct sockaddr *dest_addr, socklen_t addrlen) {
    ensure_syms();
    if (g_hooks_active && buf) {
        if (len == 74) {
            drover_maybe_do_udp_discovery(&g_config, g_lib_dir, fd, buf, len,
                                          dest_addr, addrlen, real_sendto, real_send);
        } else if (g_needs_tcp_intercept && len > 0 && dest_addr == NULL &&
                   drover_sm_fast_is_tcp(fd)) {
            DroverSocketItem item;
            if (drover_sm_take_first_send(fd, &item) && item.is_tcp) {
                DroverProxySendResult r = drover_handle_first_tcp_send(
                    &g_config.proxy, fd, real_send, real_recv, buf, len, flags);
                if (r == DROVER_PROXY_HANDLED) {
                    return (ssize_t)len;
                }
                if (r == DROVER_PROXY_ERROR) {
                    return -1;
                }
            }
        }
    }
    return real_sendto(fd, buf, len, flags, dest_addr, addrlen);
}

ssize_t send(int fd, const void *buf, size_t len, int flags) {
    ensure_syms();
    if (g_hooks_active && buf && len > 0) {
        if (len == 74 && drover_is_udp_discovery_header(buf, len) && drover_sm_is_udp(fd)) {
            drover_maybe_do_udp_discovery(&g_config, g_lib_dir, fd, buf, len,
                                          NULL, 0, real_sendto, real_send);
        } else if (g_needs_tcp_intercept && drover_sm_fast_is_tcp(fd)) {
            DroverSocketItem item;
            if (drover_sm_take_first_send(fd, &item) && item.is_tcp) {
                DroverProxySendResult r = drover_handle_first_tcp_send(
                    &g_config.proxy, fd, real_send, real_recv, buf, len, flags);
                if (r == DROVER_PROXY_HANDLED) {
                    return (ssize_t)len;
                }
                if (r == DROVER_PROXY_ERROR) {
                    return -1;
                }
            }
        }
    }
    return real_send(fd, buf, len, flags);
}

ssize_t sendmsg(int fd, const struct msghdr *msg, int flags) {
    ensure_syms();
    if (g_hooks_active && msg && msg->msg_iov && msg->msg_iovlen > 0) {
        unsigned char hdr4[4] = {0, 0, 0, 0};
        size_t total = drover_inspect_iovec_header(msg->msg_iov, (int)msg->msg_iovlen, hdr4);
        if (total == 74) {
            drover_maybe_do_udp_discovery(&g_config, g_lib_dir, fd, hdr4, total,
                                          (const struct sockaddr *)msg->msg_name,
                                          msg->msg_namelen, real_sendto, real_send);
        } else if (g_needs_tcp_intercept && total > 0 && drover_sm_fast_is_tcp(fd)) {
            DroverSocketItem item;
            if (drover_sm_take_first_send(fd, &item) && item.is_tcp) {
                size_t gathered_len = 0;
                uint8_t *gathered = gather_iovec(msg->msg_iov, (int)msg->msg_iovlen, &gathered_len);
                if (gathered) {
                    DroverProxySendResult r = drover_handle_first_tcp_send(
                        &g_config.proxy, fd, real_send, real_recv, gathered, gathered_len, flags);
                    int saved_errno = errno;
                    free(gathered);
                    errno = saved_errno;
                    if (r == DROVER_PROXY_HANDLED) {
                        return (ssize_t)gathered_len;
                    }
                    if (r == DROVER_PROXY_ERROR) {
                        return -1;
                    }
                }
            }
        }
    }
    return real_sendmsg(fd, msg, flags);
}

int sendmmsg(int fd, struct mmsghdr *msgvec, unsigned int vlen, int flags) {
    ensure_syms();
    if (g_hooks_active && msgvec && vlen > 0) {
        for (unsigned int i = 0; i < vlen; ++i) {
            const struct msghdr *m = &msgvec[i].msg_hdr;
            if (m->msg_iov && m->msg_iovlen > 0) {
                unsigned char hdr4[4] = {0, 0, 0, 0};
                size_t total = drover_inspect_iovec_header(m->msg_iov, (int)m->msg_iovlen, hdr4);
                if (total == 74) {
                    drover_maybe_do_udp_discovery(&g_config, g_lib_dir, fd, hdr4, total,
                                                  (const struct sockaddr *)m->msg_name,
                                                  m->msg_namelen, real_sendto, real_send);
                }
            }
        }
    }
    return real_sendmmsg(fd, msgvec, vlen, flags);
}

ssize_t write(int fd, const void *buf, size_t count) {
    ensure_syms();
    if (g_hooks_active && g_needs_tcp_intercept && buf && count > 0 &&
        drover_sm_fast_is_tcp(fd)) {
        DroverSocketItem item;
        if (drover_sm_take_first_send(fd, &item) && item.is_tcp) {
            DroverProxySendResult r = drover_handle_first_tcp_send(
                &g_config.proxy, fd, real_send, real_recv, buf, count, 0);
            if (r == DROVER_PROXY_HANDLED) {
                return (ssize_t)count;
            }
            if (r == DROVER_PROXY_ERROR) {
                return -1;
            }
        }
    }
    return real_write(fd, buf, count);
}

ssize_t writev(int fd, const struct iovec *iov, int iovcnt) {
    ensure_syms();
    if (g_hooks_active && g_needs_tcp_intercept && iov && iovcnt > 0 &&
        drover_sm_fast_is_tcp(fd)) {
        DroverSocketItem item;
        if (drover_sm_take_first_send(fd, &item) && item.is_tcp) {
            size_t total = 0;
            uint8_t *gathered = gather_iovec(iov, iovcnt, &total);
            if (gathered) {
                DroverProxySendResult r = drover_handle_first_tcp_send(
                    &g_config.proxy, fd, real_send, real_recv, gathered, total, 0);
                int saved_errno = errno;
                free(gathered);
                errno = saved_errno;
                if (r == DROVER_PROXY_HANDLED) {
                    return (ssize_t)total;
                }
                if (r == DROVER_PROXY_ERROR) {
                    return -1;
                }
            }
        }
    }
    return real_writev(fd, iov, iovcnt);
}

ssize_t recv(int fd, void *buf, size_t len, int flags) {
    ensure_syms();
    if (g_hooks_active && g_config.proxy.is_socks5 && drover_sm_fast_is_fake_proxy(fd)) {
        ssize_t res = 0;
        if (drover_try_recv_proxy_reply(fd, real_recv, buf, len, flags, &res)) {
            return res;
        }
    }
    return real_recv(fd, buf, len, flags);
}

ssize_t recvmsg(int fd, struct msghdr *msg, int flags) {
    ensure_syms();
    if (g_hooks_active && g_config.proxy.is_socks5 && drover_sm_fast_is_fake_proxy(fd) &&
        msg && msg->msg_iov && msg->msg_iovlen > 0) {
        for (size_t i = 0; i < (size_t)msg->msg_iovlen; ++i) {
            if (msg->msg_iov[i].iov_base && msg->msg_iov[i].iov_len > 0) {
                ssize_t res = 0;
                if (drover_try_recv_proxy_reply(fd, real_recv, msg->msg_iov[i].iov_base,
                                                msg->msg_iov[i].iov_len, flags, &res)) {
                    msg->msg_flags = 0;
                    return res;
                }
                break;
            }
        }
    }
    return real_recvmsg(fd, msg, flags);
}

ssize_t read(int fd, void *buf, size_t count) {
    ensure_syms();
    if (g_hooks_active && g_config.proxy.is_socks5 && drover_sm_fast_is_fake_proxy(fd)) {
        ssize_t res = 0;
        if (drover_try_recv_proxy_reply(fd, real_recv, buf, count, 0, &res)) {
            return res;
        }
    }
    return real_read(fd, buf, count);
}

ssize_t readv(int fd, const struct iovec *iov, int iovcnt) {
    ensure_syms();
    if (g_hooks_active && g_config.proxy.is_socks5 && drover_sm_fast_is_fake_proxy(fd) &&
        iov && iovcnt > 0) {
        for (int i = 0; i < iovcnt; ++i) {
            if (iov[i].iov_base && iov[i].iov_len > 0) {
                ssize_t res = 0;
                if (drover_try_recv_proxy_reply(fd, real_recv, iov[i].iov_base,
                                                iov[i].iov_len, 0, &res)) {
                    return res;
                }
                break;
            }
        }
    }
    return real_readv(fd, iov, iovcnt);
}

char *getenv(const char *name) {
    ensure_syms();
    if (suppress_proxy_env(name)) {
        return NULL;
    }
    char *spoofed = spoof_proxy_env(name);
    if (spoofed) {
        return spoofed;
    }
    return real_getenv(name);
}

char *secure_getenv(const char *name) {
    ensure_syms();
    if (suppress_proxy_env(name)) {
        return NULL;
    }
    char *spoofed = spoof_proxy_env(name);
    if (spoofed) {
        return spoofed;
    }
    if (real_secure_getenv) {
        return real_secure_getenv(name);
    }
    return real_getenv(name);
}

int execve(const char *pathname, char *const argv[], char *const envp[]) {
    ensure_syms();
    if (g_hooks_active && envp) {
        bool propagate = drover_should_propagate_to_child(pathname);
        char **child_env = drover_env_prepare_child(envp, "LD_PRELOAD", g_lib_path, propagate);
        if (child_env) {
            int rc = real_execve(pathname, argv, child_env);
            int saved = errno;
            drover_env_free(child_env);
            errno = saved;
            return rc;
        }
    }
    return real_execve(pathname, argv, envp);
}

int posix_spawn(pid_t *pid, const char *path, const posix_spawn_file_actions_t *file_actions,
                const posix_spawnattr_t *attrp, char *const argv[], char *const envp[]) {
    ensure_syms();
    if (g_hooks_active && envp) {
        bool propagate = drover_should_propagate_to_child(path);
        char **child_env = drover_env_prepare_child(envp, "LD_PRELOAD", g_lib_path, propagate);
        if (child_env) {
            int rc = real_posix_spawn(pid, path, file_actions, attrp, argv, child_env);
            drover_env_free(child_env);
            return rc;
        }
    }
    return real_posix_spawn(pid, path, file_actions, attrp, argv, envp);
}

int posix_spawnp(pid_t *pid, const char *file, const posix_spawn_file_actions_t *file_actions,
                 const posix_spawnattr_t *attrp, char *const argv[], char *const envp[]) {
    ensure_syms();
    if (g_hooks_active && envp) {
        bool propagate = drover_should_propagate_to_child(file);
        char **child_env = drover_env_prepare_child(envp, "LD_PRELOAD", g_lib_path, propagate);
        if (child_env) {
            int rc = real_posix_spawnp(pid, file, file_actions, attrp, argv, child_env);
            drover_env_free(child_env);
            return rc;
        }
    }
    return real_posix_spawnp(pid, file, file_actions, attrp, argv, envp);
}
