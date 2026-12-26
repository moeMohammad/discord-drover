#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "../common/drover_config.h"
#include "../common/env_helper.h"
#include "../common/process_filter.h"
#include "../common/proxy_translator.h"
#include "../common/socket_manager.h"
#include "../common/udp_bypass.h"

#include <assert.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

static void test_proxy_parse(void) {
    DroverProxyConfig p;

    /* Empty / direct mode */
    assert(!drover_proxy_parse("", &p));
    assert(!p.is_specified);

    /* Basic HTTP */
    assert(drover_proxy_parse("http://127.0.0.1:1080", &p));
    assert(p.is_specified && p.is_http && !p.is_socks5 && !p.is_auth);
    assert(strcmp(p.host, "127.0.0.1") == 0);
    assert(p.port == 1080);
    assert(strcmp(p.http_env, "http://127.0.0.1:1080") == 0);
    assert(strcmp(p.chrome_proxy, "http://127.0.0.1:1080") == 0);

    /* Bare host:port normalized to http */
    assert(drover_proxy_parse("proxy.local:8080/", &p));
    assert(p.is_specified && p.is_http && p.port == 8080);
    assert(strcmp(p.chrome_proxy, "http://proxy.local:8080") == 0);

    /* https normalized to http (matches upstream Options.pas) */
    assert(drover_proxy_parse("https://10.0.0.1:3128", &p));
    assert(p.is_specified && p.is_http && p.port == 3128);

    /* HTTP with auth + special chars percent-encoded in http_env */
    assert(drover_proxy_parse("http://user:p@ss word@127.0.0.1:8888", &p));
    assert(p.is_specified && p.is_http && p.is_auth);
    assert(strcmp(p.login, "user") == 0);
    assert(strcmp(p.password, "p@ss word") == 0);
    assert(strcmp(p.http_env, "http://user:p%40ss%20word@127.0.0.1:8888") == 0);
    assert(strcmp(p.chrome_proxy, "http://127.0.0.1:8888") == 0);
    assert(strncmp(p.basic_auth_hdr, "Proxy-Authorization: Basic ", 27) == 0);

    /* SOCKS5 */
    assert(drover_proxy_parse("socks5://127.0.0.1:1080", &p));
    assert(p.is_specified && p.is_socks5 && !p.is_http && !p.is_auth);
    assert(strcmp(p.http_env, "http://127.0.0.1:1080") == 0);
    assert(strcmp(p.chrome_proxy, "socks5://127.0.0.1:1080") == 0);

    /* IPv6 bracketed host */
    assert(drover_proxy_parse("socks5://[::1]:1080", &p));
    assert(p.is_specified && p.is_socks5);
    assert(strcmp(p.host, "[::1]") == 0 && p.port == 1080);

    /* Invalid inputs */
    assert(!drover_proxy_parse("ftp://127.0.0.1:21", &p));
    assert(!drover_proxy_parse("http://127.0.0.1:99999", &p));
    assert(!drover_proxy_parse("http://127.0.0.1:0", &p));
    printf("[PASS] test_proxy_parse\n");
}

static void test_config_ini(void) {
    char tmp[] = "/tmp/drover-test-ini-XXXXXX";
    int fd = mkstemp(tmp);
    assert(fd >= 0);
    const char *ini =
        "; leading comment\n"
        "[other]\n"
        "proxy = http://9.9.9.9:9999\n"
        "[Drover]\n"
        "  Proxy = http://alice:secret@127.0.0.1:8118 ; inline comment\n";
    assert(write(fd, ini, strlen(ini)) == (ssize_t)strlen(ini));
    close(fd);

    DroverConfig cfg;
    assert(drover_config_load_file(tmp, &cfg));
    assert(cfg.proxy.is_specified && cfg.proxy.is_http && cfg.proxy.is_auth);
    assert(strcmp(cfg.proxy.login, "alice") == 0);
    assert(strcmp(cfg.proxy.password, "secret") == 0);
    assert(strcmp(cfg.proxy.host, "127.0.0.1") == 0 && cfg.proxy.port == 8118);
    assert(strcmp(cfg.proxy.basic_auth_hdr, "Proxy-Authorization: Basic YWxpY2U6c2VjcmV0") == 0);

    unlink(tmp);
    printf("[PASS] test_config_ini\n");
}

static void test_socket_manager(void) {
    drover_sm_reset();

    int sock_type = SOCK_DGRAM;
#ifdef SOCK_NONBLOCK
    sock_type |= SOCK_NONBLOCK;
#endif
#ifdef SOCK_CLOEXEC
    sock_type |= SOCK_CLOEXEC;
#endif
    drover_sm_add(42, sock_type, IPPROTO_UDP);
    assert(drover_sm_fast_is_tracked(42));
    assert(!drover_sm_fast_is_tcp(42));
    assert(drover_sm_try_mark_udp_discovery(42));
    assert(!drover_sm_try_mark_udp_discovery(42)); /* only once per socket */

    /* Simulate FD reuse as TCP socket (even without remove) */
    drover_sm_add(42, SOCK_STREAM, IPPROTO_TCP);
    assert(drover_sm_fast_is_tcp(42));
    DroverSocketItem item;
    assert(drover_sm_take_first_send(42, &item));
    assert(item.is_tcp);
    assert(!drover_sm_take_first_send(42, &item)); /* only once */

    drover_sm_set_fake_http_proxy(42);
    assert(drover_sm_fast_is_fake_proxy(42));
    drover_sm_remove(42);
    assert(!drover_sm_fast_is_tracked(42));
    assert(!drover_sm_fast_is_tcp(42));
    assert(!drover_sm_fast_is_fake_proxy(42));

    printf("[PASS] test_socket_manager\n");
}

static void test_udp_header_and_iovec(void) {
    unsigned char pkt[74];
    memset(pkt, 0xAA, sizeof(pkt));
    pkt[0] = 0x00;
    pkt[1] = 0x01;
    pkt[2] = 0x00;
    pkt[3] = 0x46;

    assert(drover_is_udp_discovery_header(pkt, 74));
    assert(!drover_is_udp_discovery_header(pkt, 73));
    assert(!drover_is_udp_discovery_header(pkt, 75));

    /* Split header across 3 iovecs */
    struct iovec iov[3];
    iov[0].iov_base = pkt;
    iov[0].iov_len = 2;
    iov[1].iov_base = pkt + 2;
    iov[1].iov_len = 2;
    iov[2].iov_base = pkt + 4;
    iov[2].iov_len = 70;
    unsigned char hdr4[4] = {0};
    size_t total = drover_inspect_iovec_header(iov, 3, hdr4);
    assert(total == 74);
    assert(drover_is_udp_discovery_header(hdr4, total));

    printf("[PASS] test_udp_header_and_iovec\n");
}

static void test_process_filter_and_env_helper(void) {
    assert(drover_is_discord_process_path("/home/u/.config/discord/app-1.0.177/Discord"));
    assert(drover_is_discord_process_path("/home/u/.config/discord/phoenix-2.0.102204/bin/discord-phoenix"));
    assert(drover_is_discord_process_path("/home/u/.config/discord/phoenix-2.0.102204/lib/discord-phoenix/discord_media"));
    assert(drover_is_discord_process_path("/Users/u/Library/Application Support/discord-drover/cache/stable/phoenix-2.0.102170/Discord.app/Contents/MacOS/Discord"));
    assert(drover_is_discord_process_path("/Users/u/Library/Application Support/discord-drover/cache/stable/phoenix-2.0.102170/Discord.app/Contents/Helpers/Discord Helper (Media Engine).app/Contents/MacOS/Discord Helper (Media Engine)"));
    assert(!drover_is_discord_process_path("/usr/bin/firefox"));
    assert(!drover_is_discord_process_path("/usr/bin/xdg-open"));
    assert(!drover_is_discord_process_path("/bin/sh"));

    /* Shell wrappers must propagate LD_PRELOAD, while external apps must strip it */
    assert(drover_should_propagate_to_child("/bin/sh"));
    assert(drover_should_propagate_to_child("/proc/self/exe"));
    assert(drover_should_propagate_to_child("/home/u/.config/discord/phoenix-2.0.102204/bin/discord-phoenix"));
    assert(!drover_should_propagate_to_child("/usr/bin/xdg-open"));
    assert(!drover_should_propagate_to_child("/usr/bin/open"));

    char *orig_env[] = {
        "PATH=/usr/bin",
        "LD_PRELOAD=/opt/other.so:/home/u/.local/lib/discord-drover/libdrover.so",
        "DROVER_FORCE_ACTIVE=1",
        NULL
    };
    char **stripped = drover_env_prepare_child(
        orig_env, "LD_PRELOAD", "/home/u/.local/lib/discord-drover/libdrover.so", false);
    assert(stripped != NULL);
    bool saw_other = false;
    for (int i = 0; stripped[i]; ++i) {
        assert(strstr(stripped[i], "libdrover.so") == NULL);
        assert(strncmp(stripped[i], "DROVER_FORCE_ACTIVE=", 20) != 0);
        if (strcmp(stripped[i], "LD_PRELOAD=/opt/other.so") == 0) {
            saw_other = true;
        }
    }
    assert(saw_other);
    drover_env_free(stripped);

    char *no_preload_env[] = {"PATH=/usr/bin", NULL};
    char **added = drover_env_prepare_child(
        no_preload_env, "LD_PRELOAD", "/lib/libdrover.so", true);
    assert(added != NULL);
    bool saw_added = false;
    for (int i = 0; added[i]; ++i) {
        if (strcmp(added[i], "LD_PRELOAD=/lib/libdrover.so") == 0) {
            saw_added = true;
        }
    }
    assert(saw_added);
    drover_env_free(added);

    printf("[PASS] test_process_filter_and_env_helper\n");
}

static ssize_t sp_send(int fd, const void *buf, size_t len, int flags) {
    return send(fd, buf, len, flags);
}

static ssize_t sp_recv(int fd, void *buf, size_t len, int flags) {
    return recv(fd, buf, len, flags);
}

static void test_http_auth_injection(void) {
    drover_sm_reset();
    int sv[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    DroverProxyConfig proxy;
    assert(drover_proxy_parse("http://alice:secret@127.0.0.1:8080", &proxy));

    const char *req =
        "CONNECT discord.com:443 HTTP/1.1\r\n"
        "Host: discord.com:443\r\n"
        "User-Agent: TestClient\r\n\r\n";
    DroverProxySendResult res = drover_handle_first_tcp_send(
        &proxy, sv[0], sp_send, sp_recv, req, strlen(req), 0);
    assert(res == DROVER_PROXY_HANDLED);

    char got[1024];
    ssize_t n = recv(sv[1], got, sizeof(got) - 1, 0);
    assert(n > 0);
    got[n] = '\0';
    assert(strstr(got, "Proxy-Authorization: Basic YWxpY2U6c2VjcmV0\r\n") != NULL);
    assert(strstr(got, "Host: discord.com:443\r\n") != NULL);

    close(sv[0]);
    close(sv[1]);
    printf("[PASS] test_http_auth_injection\n");
}

int main(void) {
    test_proxy_parse();
    test_config_ini();
    test_socket_manager();
    test_udp_header_and_iovec();
    test_process_filter_and_env_helper();
    test_http_auth_injection();
    printf("All unit tests passed!\n");
    return 0;
}
