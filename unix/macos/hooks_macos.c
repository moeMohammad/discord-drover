#include "../common/drover_config.h"
#include "../common/drover_log.h"
#include "../common/env_helper.h"
#include "../common/process_filter.h"
#include "../common/proxy_translator.h"
#include "../common/socket_manager.h"
#include "../common/udp_bypass.h"

#include <CoreFoundation/CoreFoundation.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <dlfcn.h>
#include <errno.h>
#include <mach-o/dyld.h>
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

#define DYLD_INTERPOSE(_replacement, _replacee)                                       \
    __attribute__((used)) static struct {                                             \
        const void *replacement;                                                      \
        const void *replacee;                                                         \
    } _interpose_##_replacee __attribute__((section("__DATA,__interpose"))) = {       \
        (const void *)(unsigned long)&_replacement,                                   \
        (const void *)(unsigned long)&_replacee                                       \
    };

static bool g_hooks_active = false;
static bool g_needs_tcp_intercept = false;
static DroverConfig g_config;
static char g_lib_path[1024];
static char g_lib_dir[1024];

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
static void drover_macos_init(void) {
    drover_sm_init();
    drover_log_init();
    detect_lib_location();

    char exe_path[1024];
    uint32_t size = (uint32_t)sizeof(exe_path);
    if (_NSGetExecutablePath(exe_path, &size) != 0) {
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

/* Inside a DYLD_INTERPOSE library, calling libc functions directly invokes the real symbol. */
static ssize_t raw_sendto_wrapper(int fd, const void *buf, size_t len, int flags,
                                  const struct sockaddr *addr, socklen_t addrlen) {
    return sendto(fd, buf, len, flags, addr, addrlen);
}

static ssize_t raw_send_wrapper(int fd, const void *buf, size_t len, int flags) {
    return send(fd, buf, len, flags);
}

static ssize_t raw_recv_wrapper(int fd, void *buf, size_t len, int flags) {
    return recv(fd, buf, len, flags);
}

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

static bool is_stock_macos_discord_launcher(const char *path) {
    if (!path) {
        return false;
    }
    return strcmp(path, "/Applications/Discord.app/Contents/MacOS/Discord") == 0 ||
           strcmp(path, "/Applications/DiscordPTB.app/Contents/MacOS/DiscordPTB") == 0 ||
           strcmp(path, "/Applications/Discord PTB.app/Contents/MacOS/Discord PTB") == 0 ||
           strcmp(path, "/Applications/DiscordCanary.app/Contents/MacOS/DiscordCanary") == 0 ||
           strcmp(path, "/Applications/Discord Canary.app/Contents/MacOS/Discord Canary") == 0 ||
           strcmp(path, "/Applications/DiscordDevelopment.app/Contents/MacOS/DiscordDevelopment") == 0 ||
           strcmp(path, "/Applications/Discord Development.app/Contents/MacOS/Discord Development") == 0;
}

static int drover_socket(int domain, int type, int protocol) {
    int fd = socket(domain, type, protocol);
    if (g_hooks_active && fd >= 0 && (domain == AF_INET || domain == AF_INET6)) {
        drover_sm_add(fd, type, protocol);
    }
    return fd;
}
DYLD_INTERPOSE(drover_socket, socket)

static int drover_close(int fd) {
    if (g_hooks_active && drover_sm_fast_is_tracked(fd)) {
        drover_sm_remove(fd);
    }
    return close(fd);
}
DYLD_INTERPOSE(drover_close, close)

static int drover_dup2(int oldfd, int newfd) {
    if (g_hooks_active && oldfd != newfd && drover_sm_fast_is_tracked(newfd)) {
        drover_sm_remove(newfd);
    }
    return dup2(oldfd, newfd);
}
DYLD_INTERPOSE(drover_dup2, dup2)

static ssize_t drover_sendto(int fd, const void *buf, size_t len, int flags,
                             const struct sockaddr *dest_addr, socklen_t addrlen) {
    if (g_hooks_active && buf) {
        if (len == 74) {
            drover_maybe_do_udp_discovery(&g_config, g_lib_dir, fd, buf, len,
                                          dest_addr, addrlen, raw_sendto_wrapper, raw_send_wrapper);
        } else if (g_needs_tcp_intercept && len > 0 && dest_addr == NULL &&
                   drover_sm_fast_is_tcp(fd)) {
            DroverSocketItem item;
            if (drover_sm_take_first_send(fd, &item) && item.is_tcp) {
                DroverProxySendResult r = drover_handle_first_tcp_send(
                    &g_config.proxy, fd, raw_send_wrapper, raw_recv_wrapper, buf, len, flags);
                if (r == DROVER_PROXY_HANDLED) {
                    return (ssize_t)len;
                }
                if (r == DROVER_PROXY_ERROR) {
                    return -1;
                }
            }
        }
    }
    return sendto(fd, buf, len, flags, dest_addr, addrlen);
}
DYLD_INTERPOSE(drover_sendto, sendto)

static ssize_t drover_send(int fd, const void *buf, size_t len, int flags) {
    if (g_hooks_active && buf && len > 0) {
        if (len == 74 && drover_is_udp_discovery_header(buf, len) && drover_sm_is_udp(fd)) {
            drover_maybe_do_udp_discovery(&g_config, g_lib_dir, fd, buf, len,
                                          NULL, 0, raw_sendto_wrapper, raw_send_wrapper);
        } else if (g_needs_tcp_intercept && drover_sm_fast_is_tcp(fd)) {
            DroverSocketItem item;
            if (drover_sm_take_first_send(fd, &item) && item.is_tcp) {
                DroverProxySendResult r = drover_handle_first_tcp_send(
                    &g_config.proxy, fd, raw_send_wrapper, raw_recv_wrapper, buf, len, flags);
                if (r == DROVER_PROXY_HANDLED) {
                    return (ssize_t)len;
                }
                if (r == DROVER_PROXY_ERROR) {
                    return -1;
                }
            }
        }
    }
    return send(fd, buf, len, flags);
}
DYLD_INTERPOSE(drover_send, send)

static ssize_t drover_sendmsg(int fd, const struct msghdr *msg, int flags) {
    if (g_hooks_active && msg && msg->msg_iov && msg->msg_iovlen > 0) {
        unsigned char hdr4[4] = {0, 0, 0, 0};
        size_t total = drover_inspect_iovec_header(msg->msg_iov, (int)msg->msg_iovlen, hdr4);
        if (total == 74) {
            drover_maybe_do_udp_discovery(&g_config, g_lib_dir, fd, hdr4, total,
                                          (const struct sockaddr *)msg->msg_name,
                                          msg->msg_namelen, raw_sendto_wrapper, raw_send_wrapper);
        } else if (g_needs_tcp_intercept && total > 0 && drover_sm_fast_is_tcp(fd)) {
            DroverSocketItem item;
            if (drover_sm_take_first_send(fd, &item) && item.is_tcp) {
                size_t gathered_len = 0;
                uint8_t *gathered = gather_iovec(msg->msg_iov, (int)msg->msg_iovlen, &gathered_len);
                if (gathered) {
                    DroverProxySendResult r = drover_handle_first_tcp_send(
                        &g_config.proxy, fd, raw_send_wrapper, raw_recv_wrapper,
                        gathered, gathered_len, flags);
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
    return sendmsg(fd, msg, flags);
}
DYLD_INTERPOSE(drover_sendmsg, sendmsg)

static ssize_t drover_write(int fd, const void *buf, size_t count) {
    if (g_hooks_active && g_needs_tcp_intercept && buf && count > 0 &&
        drover_sm_fast_is_tcp(fd)) {
        DroverSocketItem item;
        if (drover_sm_take_first_send(fd, &item) && item.is_tcp) {
            DroverProxySendResult r = drover_handle_first_tcp_send(
                &g_config.proxy, fd, raw_send_wrapper, raw_recv_wrapper, buf, count, 0);
            if (r == DROVER_PROXY_HANDLED) {
                return (ssize_t)count;
            }
            if (r == DROVER_PROXY_ERROR) {
                return -1;
            }
        }
    }
    return write(fd, buf, count);
}
DYLD_INTERPOSE(drover_write, write)

static ssize_t drover_writev(int fd, const struct iovec *iov, int iovcnt) {
    if (g_hooks_active && g_needs_tcp_intercept && iov && iovcnt > 0 &&
        drover_sm_fast_is_tcp(fd)) {
        DroverSocketItem item;
        if (drover_sm_take_first_send(fd, &item) && item.is_tcp) {
            size_t total = 0;
            uint8_t *gathered = gather_iovec(iov, iovcnt, &total);
            if (gathered) {
                DroverProxySendResult r = drover_handle_first_tcp_send(
                    &g_config.proxy, fd, raw_send_wrapper, raw_recv_wrapper, gathered, total, 0);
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
    return writev(fd, iov, iovcnt);
}
DYLD_INTERPOSE(drover_writev, writev)

static ssize_t drover_recv(int fd, void *buf, size_t len, int flags) {
    if (g_hooks_active && g_config.proxy.is_socks5 && drover_sm_fast_is_fake_proxy(fd)) {
        ssize_t res = 0;
        if (drover_try_recv_proxy_reply(fd, raw_recv_wrapper, buf, len, flags, &res)) {
            return res;
        }
    }
    return recv(fd, buf, len, flags);
}
DYLD_INTERPOSE(drover_recv, recv)

static ssize_t drover_recvmsg(int fd, struct msghdr *msg, int flags) {
    if (g_hooks_active && g_config.proxy.is_socks5 && drover_sm_fast_is_fake_proxy(fd) &&
        msg && msg->msg_iov && msg->msg_iovlen > 0) {
        for (int i = 0; i < msg->msg_iovlen; ++i) {
            if (msg->msg_iov[i].iov_base && msg->msg_iov[i].iov_len > 0) {
                ssize_t res = 0;
                if (drover_try_recv_proxy_reply(fd, raw_recv_wrapper, msg->msg_iov[i].iov_base,
                                                msg->msg_iov[i].iov_len, flags, &res)) {
                    msg->msg_flags = 0;
                    return res;
                }
                break;
            }
        }
    }
    return recvmsg(fd, msg, flags);
}
DYLD_INTERPOSE(drover_recvmsg, recvmsg)

static ssize_t drover_read(int fd, void *buf, size_t count) {
    if (g_hooks_active && g_config.proxy.is_socks5 && drover_sm_fast_is_fake_proxy(fd)) {
        ssize_t res = 0;
        if (drover_try_recv_proxy_reply(fd, raw_recv_wrapper, buf, count, 0, &res)) {
            return res;
        }
    }
    return read(fd, buf, count);
}
DYLD_INTERPOSE(drover_read, read)

static ssize_t drover_readv(int fd, const struct iovec *iov, int iovcnt) {
    if (g_hooks_active && g_config.proxy.is_socks5 && drover_sm_fast_is_fake_proxy(fd) &&
        iov && iovcnt > 0) {
        for (int i = 0; i < iovcnt; ++i) {
            if (iov[i].iov_base && iov[i].iov_len > 0) {
                ssize_t res = 0;
                if (drover_try_recv_proxy_reply(fd, raw_recv_wrapper, iov[i].iov_base,
                                                iov[i].iov_len, 0, &res)) {
                    return res;
                }
                break;
            }
        }
    }
    return readv(fd, iov, iovcnt);
}
DYLD_INTERPOSE(drover_readv, readv)

static char *drover_getenv(const char *name) {
    if (g_hooks_active && g_config.proxy.is_specified && name) {
        if (strcasecmp(name, "http_proxy") == 0 || strcasecmp(name, "https_proxy") == 0) {
            return g_config.proxy.http_env;
        }
        if (strcasecmp(name, "no_proxy") == 0 || strcasecmp(name, "all_proxy") == 0) {
            return NULL;
        }
    }
    return getenv(name);
}
DYLD_INTERPOSE(drover_getenv, getenv)

static CFDictionaryRef drover_SCDynamicStoreCopyProxies(SCDynamicStoreRef store) {
    if (!g_hooks_active || !g_config.proxy.is_specified) {
        return SCDynamicStoreCopyProxies(store);
    }

    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 8, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!dict) {
        return SCDynamicStoreCopyProxies(store);
    }

    int one = 1;
    int port_val = (int)g_config.proxy.port;
    CFNumberRef cf_one = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &one);
    CFNumberRef cf_port = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &port_val);
    CFStringRef cf_host = CFStringCreateWithCString(
        kCFAllocatorDefault, g_config.proxy.host, kCFStringEncodingUTF8);
    CFArrayRef cf_empty = CFArrayCreate(kCFAllocatorDefault, NULL, 0, &kCFTypeArrayCallBacks);

    if (cf_one && cf_port && cf_host && cf_empty) {
        CFDictionarySetValue(dict, kSCPropNetProxiesHTTPEnable, cf_one);
        CFDictionarySetValue(dict, kSCPropNetProxiesHTTPProxy, cf_host);
        CFDictionarySetValue(dict, kSCPropNetProxiesHTTPPort, cf_port);
        CFDictionarySetValue(dict, kSCPropNetProxiesHTTPSEnable, cf_one);
        CFDictionarySetValue(dict, kSCPropNetProxiesHTTPSProxy, cf_host);
        CFDictionarySetValue(dict, kSCPropNetProxiesHTTPSPort, cf_port);
        CFDictionarySetValue(dict, kSCPropNetProxiesExceptionsList, cf_empty);
    }

    if (cf_one) CFRelease(cf_one);
    if (cf_port) CFRelease(cf_port);
    if (cf_host) CFRelease(cf_host);
    if (cf_empty) CFRelease(cf_empty);

    return dict;
}
DYLD_INTERPOSE(drover_SCDynamicStoreCopyProxies, SCDynamicStoreCopyProxies)

static int drover_execve(const char *pathname, char *const argv[], char *const envp[]) {
    if (g_hooks_active && envp) {
        const char *actual_path = pathname;
        if (is_stock_macos_discord_launcher(pathname)) {
            const char *launcher = drover_raw_getenv("DROVER_LAUNCHER_BIN");
            if (launcher && launcher[0] != '\0' && access(launcher, X_OK) == 0) {
                drover_logf("redirecting execve %s -> %s", pathname, launcher);
                actual_path = launcher;
            }
        }
        bool propagate = drover_should_propagate_to_child(actual_path);
        char **child_env = drover_env_prepare_child(
            envp, "DYLD_INSERT_LIBRARIES", g_lib_path, propagate);
        if (child_env) {
            int rc = execve(actual_path, argv, child_env);
            int saved = errno;
            drover_env_free(child_env);
            errno = saved;
            return rc;
        }
    }
    return execve(pathname, argv, envp);
}
DYLD_INTERPOSE(drover_execve, execve)

static int drover_posix_spawn(pid_t *pid, const char *path,
                              const posix_spawn_file_actions_t *file_actions,
                              const posix_spawnattr_t *attrp,
                              char *const argv[], char *const envp[]) {
    if (g_hooks_active && envp) {
        const char *actual_path = path;
        if (is_stock_macos_discord_launcher(path)) {
            const char *launcher = drover_raw_getenv("DROVER_LAUNCHER_BIN");
            if (launcher && launcher[0] != '\0' && access(launcher, X_OK) == 0) {
                drover_logf("redirecting posix_spawn %s -> %s", path, launcher);
                actual_path = launcher;
            }
        }
        bool propagate = drover_should_propagate_to_child(actual_path);
        char **child_env = drover_env_prepare_child(
            envp, "DYLD_INSERT_LIBRARIES", g_lib_path, propagate);
        if (child_env) {
            int rc = posix_spawn(pid, actual_path, file_actions, attrp, argv, child_env);
            drover_env_free(child_env);
            return rc;
        }
    }
    return posix_spawn(pid, path, file_actions, attrp, argv, envp);
}
DYLD_INTERPOSE(drover_posix_spawn, posix_spawn)

static int drover_posix_spawnp(pid_t *pid, const char *file,
                               const posix_spawn_file_actions_t *file_actions,
                               const posix_spawnattr_t *attrp,
                               char *const argv[], char *const envp[]) {
    if (g_hooks_active && envp) {
        bool propagate = drover_should_propagate_to_child(file);
        char **child_env = drover_env_prepare_child(
            envp, "DYLD_INSERT_LIBRARIES", g_lib_path, propagate);
        if (child_env) {
            int rc = posix_spawnp(pid, file, file_actions, attrp, argv, child_env);
            drover_env_free(child_env);
            return rc;
        }
    }
    return posix_spawnp(pid, file, file_actions, attrp, argv, envp);
}
DYLD_INTERPOSE(drover_posix_spawnp, posix_spawnp)
