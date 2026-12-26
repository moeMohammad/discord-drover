#!/usr/bin/env python3
"""
End-to-end integration test for TCP proxy interception on Linux & macOS:
  1. HTTP CONNECT -> SOCKS5 translation (including non-blocking sockets & recv/read)
  2. HTTP CONNECT with Basic Auth header injection
  3. getenv() spoofing for http_proxy / https_proxy / no_proxy
  4. Child process preload stripping when spawning external non-Discord binaries
"""

import base64
import os
import platform
import socket
import struct
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

PROXY_PROBE_C = r"""
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static int test_connect_flow(uint16_t port, int nonblock) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 10;

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
    if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) != 0) return 11;

    if (nonblock) {
        int fl = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    }

    const char *req =
        "CONNECT gateway.discord.gg:443 HTTP/1.1\r\n"
        "Host: gateway.discord.gg:443\r\n"
        "User-Agent: DroverTest\r\n\r\n";
    ssize_t sn = send(fd, req, strlen(req), 0);
    if (sn != (ssize_t)strlen(req)) {
        fprintf(stderr, "send returned %zd errno=%d\n", sn, errno);
        return 12;
    }

    char resp[256];
    size_t got = 0;
    while (got < sizeof(resp) - 1) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        if (poll(&pfd, 1, 3000) <= 0) break;
        ssize_t r = recv(fd, resp + got, 7, 0); /* Small chunk reads verify partial pending buffer */
        if (r > 0) {
            got += (size_t)r;
            resp[got] = '\0';
            if (strstr(resp, "\r\n\r\n")) break;
        } else if (r == 0) {
            break;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            return 13;
        }
    }

    if (strstr(resp, "200 Connection Established") == NULL) {
        fprintf(stderr, "unexpected CONNECT reply: %s\n", resp);
        return 14;
    }

    /* Exchange application bytes through established tunnel */
    const char *ping = "HELLO_TUNNEL";
    if (send(fd, ping, strlen(ping), 0) != (ssize_t)strlen(ping)) return 15;

    char echo[64];
    struct pollfd pfd = { fd, POLLIN, 0 };
    if (poll(&pfd, 1, 3000) <= 0) return 16;
    ssize_t en = recv(fd, echo, sizeof(echo) - 1, 0);
    if (en <= 0) return 17;
    echo[en] = '\0';
    if (strcmp(echo, "TUNNEL_OK") != 0) {
        fprintf(stderr, "unexpected tunnel reply: %s\n", echo);
        return 18;
    }
    close(fd);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    const char *mode = argv[1];
    uint16_t port = (uint16_t)atoi(argv[2]);

    const char *hp = getenv("http_proxy");
    const char *hsp = getenv("HTTPS_PROXY");
    const char *np = getenv("NO_PROXY");
    if (!hp || !hsp || np != NULL) {
        fprintf(stderr, "env spoof mismatch: hp=%s hsp=%s np=%s\n",
                hp ? hp : "(null)", hsp ? hsp : "(null)", np ? np : "(null)");
        return 3;
    }

    if (strcmp(mode, "socks5") == 0) {
        int rc = test_connect_flow(port, 0);
        if (rc != 0) return rc;
        rc = test_connect_flow(port, 1);
        if (rc != 0) return rc + 100;
    } else if (strcmp(mode, "http_auth") == 0) {
        int rc = test_connect_flow(port, 0);
        if (rc != 0) return rc;
    } else if (strcmp(mode, "spawn_external") == 0) {
        /* Verify spawning an external non-Discord binary strips preload variable */
        const char *target = (argc >= 4) ? argv[3] : "/usr/bin/env";
        pid_t pid = 0;
        char *child_argv[] = { (char *)target, NULL };
        if (posix_spawn(&pid, target, NULL, NULL, child_argv, environ) != 0) return 20;
        int status = 0;
        waitpid(pid, &status, 0);
        return WIFEXITED(status) ? WEXITSTATUS(status) : 21;
    }
    return 0;
}
"""

EXTERNAL_CHILD_C = r"""
#include <stdio.h>
#include <stdlib.h>

int main(void) {
#ifdef __APPLE__
    const char *v = getenv("DYLD_INSERT_LIBRARIES");
    printf("DYLD_INSERT_LIBRARIES=%s\n", v ? v : "");
#else
    const char *v = getenv("LD_PRELOAD");
    printf("LD_PRELOAD=%s\n", v ? v : "");
#endif
    return 0;
}
"""

MACOS_SC_PROBE_C = r"""
#include <CoreFoundation/CoreFoundation.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <stdio.h>

static void print_int_key(CFDictionaryRef d, CFStringRef key, const char *label) {
    int val = -1;
    if (d) {
        CFTypeRef ref = CFDictionaryGetValue(d, key);
        if (ref && CFGetTypeID(ref) == CFNumberGetTypeID()) {
            CFNumberGetValue((CFNumberRef)ref, kCFNumberIntType, &val);
        }
    }
    printf("%s=%d\n", label, val);
}

static void print_str_key(CFDictionaryRef d, CFStringRef key, const char *label) {
    char buf[256] = "";
    if (d) {
        CFTypeRef ref = CFDictionaryGetValue(d, key);
        if (ref && CFGetTypeID(ref) == CFStringGetTypeID()) {
            CFStringGetCString((CFStringRef)ref, buf, sizeof(buf), kCFStringEncodingUTF8);
        }
    }
    printf("%s=%s\n", label, buf);
}

int main(void) {
    CFDictionaryRef d = SCDynamicStoreCopyProxies(NULL);
    print_int_key(d, kSCPropNetProxiesHTTPEnable, "HTTPEnable");
    print_str_key(d, kSCPropNetProxiesHTTPProxy, "HTTPProxy");
    print_int_key(d, kSCPropNetProxiesHTTPPort, "HTTPPort");
    print_int_key(d, kSCPropNetProxiesHTTPSEnable, "HTTPSEnable");
    print_str_key(d, kSCPropNetProxiesHTTPSProxy, "HTTPSProxy");
    print_int_key(d, kSCPropNetProxiesHTTPSPort, "HTTPSPort");
    CFIndex exc_count = -1;
    if (d) {
        CFTypeRef exc = CFDictionaryGetValue(d, kSCPropNetProxiesExceptionsList);
        if (exc && CFGetTypeID(exc) == CFArrayGetTypeID()) {
            exc_count = CFArrayGetCount((CFArrayRef)exc);
        }
        CFRelease(d);
    }
    printf("ExceptionsCount=%ld\n", (long)exc_count);
    return 0;
}
"""


def run_mock_socks5_server(srv: socket.socket, expected_conns: int, seen_targets: list) -> None:
    for _ in range(expected_conns):
        conn, _ = srv.accept()
        try:
            conn.settimeout(3.0)
            greeting = conn.recv(16)
            assert greeting[:3] == b"\x05\x01\x00", f"bad socks5 greeting: {greeting!r}"
            conn.sendall(b"\x05\x00")

            hdr = conn.recv(4)
            assert hdr == b"\x05\x01\x00\x03", f"bad socks5 req hdr: {hdr!r}"
            hlen = conn.recv(1)[0]
            host = conn.recv(hlen).decode("ascii")
            port = struct.unpack("!H", conn.recv(2))[0]
            seen_targets.append((host, port))

            # Reply with IPv4 bound address 127.0.0.1:0
            conn.sendall(b"\x05\x00\x00\x01\x7f\x00\x00\x01\x00\x00")

            data = conn.recv(64)
            assert data == b"HELLO_TUNNEL", f"bad tunnel data: {data!r}"
            conn.sendall(b"TUNNEL_OK")
        finally:
            conn.close()


def run_mock_http_auth_server(srv: socket.socket, expected_auth: str, seen_headers: list) -> None:
    conn, _ = srv.accept()
    try:
        conn.settimeout(3.0)
        buf = b""
        while b"\r\n\r\n" not in buf:
            chunk = conn.recv(1024)
            if not chunk:
                break
            buf += chunk
        text = buf.decode("utf-8", errors="replace")
        seen_headers.append(text)
        assert expected_auth in text, f"missing auth header in:\n{text}"
        conn.sendall(b"HTTP/1.1 200 Connection Established\r\n\r\n")
        data = conn.recv(64)
        assert data == b"HELLO_TUNNEL", f"bad tunnel data: {data!r}"
        conn.sendall(b"TUNNEL_OK")
    finally:
        conn.close()


def main() -> int:
    if len(sys.argv) < 2:
        print("Usage: test_proxy_integration.py <path/to/libdrover.so|dylib>", file=sys.stderr)
        return 2

    lib_path = str(Path(sys.argv[1]).resolve())
    is_macos = platform.system() == "Darwin"
    cc = "clang" if is_macos else os.environ.get("CC", "cc")
    preload_var = "DYLD_INSERT_LIBRARIES" if is_macos else "LD_PRELOAD"

    with tempfile.TemporaryDirectory(prefix="drover-proxy-test-") as td:
        td_p = Path(td)
        probe_c = td_p / "proxy_probe.c"
        probe_bin = td_p / "Discord"
        probe_c.write_text(PROXY_PROBE_C, encoding="utf-8")
        subprocess.run([cc, "-O2", str(probe_c), "-o", str(probe_bin)], check=True)

        # 1. SOCKS5 translation test (blocking + non-blocking)
        srv1 = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv1.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv1.bind(("127.0.0.1", 0))
        srv1.listen(4)
        port1 = srv1.getsockname()[1]

        seen_targets = []
        t1 = threading.Thread(target=run_mock_socks5_server, args=(srv1, 2, seen_targets), daemon=True)
        t1.start()

        ini1 = td_p / "socks5.ini"
        ini1.write_text(f"[drover]\nproxy = socks5://127.0.0.1:{port1}\n", encoding="utf-8")
        env1 = os.environ.copy()
        env1[preload_var] = lib_path
        env1["DROVER_CONFIG"] = str(ini1)
        env1["NO_PROXY"] = "discord.com"

        res1 = subprocess.run([str(probe_bin), "socks5", str(port1)], env=env1, capture_output=True, text=True)
        t1.join(timeout=4.0)
        srv1.close()
        if res1.returncode != 0 or seen_targets != [("gateway.discord.gg", 443), ("gateway.discord.gg", 443)]:
            print(f"SOCKS5 test failed: rc={res1.returncode} stderr={res1.stderr} targets={seen_targets}", file=sys.stderr)
            return 1

        # 2. HTTP Proxy Basic Auth injection test
        srv2 = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv2.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv2.bind(("127.0.0.1", 0))
        srv2.listen(2)
        port2 = srv2.getsockname()[1]

        expected_b64 = base64.b64encode(b"alice:s3cr3t").decode("ascii")
        expected_hdr = f"Proxy-Authorization: Basic {expected_b64}\r\n"
        seen_headers = []
        t2 = threading.Thread(target=run_mock_http_auth_server, args=(srv2, expected_hdr, seen_headers), daemon=True)
        t2.start()

        ini2 = td_p / "http_auth.ini"
        ini2.write_text(f"[drover]\nproxy = http://alice:s3cr3t@127.0.0.1:{port2}\n", encoding="utf-8")
        env2 = os.environ.copy()
        env2[preload_var] = lib_path
        env2["DROVER_CONFIG"] = str(ini2)
        env2["NO_PROXY"] = "*"

        res2 = subprocess.run([str(probe_bin), "http_auth", str(port2)], env=env2, capture_output=True, text=True)
        t2.join(timeout=4.0)
        srv2.close()
        if res2.returncode != 0 or not seen_headers:
            print(f"HTTP auth test failed: rc={res2.returncode} stderr={res2.stderr}", file=sys.stderr)
            return 1

        # 3. Verify external child process does NOT inherit libdrover preload
        ext_c = td_p / "external_browser.c"
        ext_bin = td_p / "external_browser"
        ext_c.write_text(EXTERNAL_CHILD_C, encoding="utf-8")
        subprocess.run([cc, "-O2", str(ext_c), "-o", str(ext_bin)], check=True)

        res3 = subprocess.run(
            [str(probe_bin), "spawn_external", "0", str(ext_bin)],
            env=env2,
            capture_output=True,
            text=True,
        )
        if res3.returncode != 0:
            print(f"External spawn test failed: rc={res3.returncode} stderr={res3.stderr}", file=sys.stderr)
            return 1
        for line in res3.stdout.splitlines():
            if line.startswith(f"{preload_var}=") and "libdrover" in line:
                print(f"External child unexpectedly inherited {line}", file=sys.stderr)
                return 1

        # 4. macOS-specific: verify SCDynamicStoreCopyProxies spoofing & Direct-mode passthrough
        sc_summary = ""
        if is_macos:
            sc_dir = td_p / "sc"
            sc_dir.mkdir()
            sc_c = sc_dir / "sc_probe.c"
            sc_bin = sc_dir / "Discord"
            sc_c.write_text(MACOS_SC_PROBE_C, encoding="utf-8")
            subprocess.run(
                [
                    cc,
                    "-O2",
                    str(sc_c),
                    "-framework",
                    "CoreFoundation",
                    "-framework",
                    "SystemConfiguration",
                    "-o",
                    str(sc_bin),
                ],
                check=True,
            )

            # Baseline without Drover
            base_env = os.environ.copy()
            base_env.pop("DYLD_INSERT_LIBRARIES", None)
            base_res = subprocess.run([str(sc_bin)], env=base_env, capture_output=True, text=True, check=True)

            # Proxy mode: must return spoofed HTTP/HTTPS host and port
            ini_sc_proxy = td_p / "sc_proxy.ini"
            ini_sc_proxy.write_text("[drover]\nproxy = socks5://127.0.0.1:41234\n", encoding="utf-8")
            env_sc_proxy = base_env.copy()
            env_sc_proxy["DYLD_INSERT_LIBRARIES"] = lib_path
            env_sc_proxy["DROVER_CONFIG"] = str(ini_sc_proxy)
            proxy_res = subprocess.run([str(sc_bin)], env=env_sc_proxy, capture_output=True, text=True, check=True)
            expected_sc = (
                "HTTPEnable=1\n"
                "HTTPProxy=127.0.0.1\n"
                "HTTPPort=41234\n"
                "HTTPSEnable=1\n"
                "HTTPSProxy=127.0.0.1\n"
                "HTTPSPort=41234\n"
                "ExceptionsCount=0\n"
            )
            if proxy_res.stdout != expected_sc:
                print(
                    f"SCDynamicStoreCopyProxies proxy spoof mismatch:\nExpected:\n{expected_sc}\nGot:\n{proxy_res.stdout}",
                    file=sys.stderr,
                )
                return 1

            # Direct mode: must NOT spoof (must match unhooked system result)
            ini_sc_direct = td_p / "sc_direct.ini"
            ini_sc_direct.write_text("[drover]\nproxy =\n", encoding="utf-8")
            env_sc_direct = base_env.copy()
            env_sc_direct["DYLD_INSERT_LIBRARIES"] = lib_path
            env_sc_direct["DROVER_CONFIG"] = str(ini_sc_direct)
            direct_res = subprocess.run([str(sc_bin)], env=env_sc_direct, capture_output=True, text=True, check=True)
            if direct_res.stdout != base_res.stdout:
                print(
                    f"SCDynamicStoreCopyProxies Direct mode should not spoof:\nBaseline:\n{base_res.stdout}\nGot:\n{direct_res.stdout}",
                    file=sys.stderr,
                )
                return 1
            sc_summary = ", SCDynamicStoreCopyProxies spoof+direct"

        print(
            f"[PASS] test_proxy_integration (SOCKS5 blocking+nonblocking, HTTP Basic auth, env spoof, child hygiene{sc_summary})"
        )
        return 0


if __name__ == "__main__":
    sys.exit(main())
