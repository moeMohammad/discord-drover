#!/usr/bin/env python3
"""
End-to-end integration test for UDP Voice IP Discovery bypass on Linux & macOS.
Compiles a native C probe + a dlopen()-ed shared module (mimicking discord_voice.node and
libdiscord_media_core), preloads the REAL libdrover.so / libdrover.dylib, and verifies:
  1. sendto() with 74-byte 0x00010046 triggers drover-packet.bin + 0x00 + 0x01 + ~50ms + real packet
  2. Subsequent 74-byte packets on the SAME socket do NOT re-send the prelude
  3. sendmsg() with split iovecs triggers the exact prelude
  4. Connected UDP send() triggers the exact prelude
  5. Calls originating inside a dlopen()-ed module (voice engine) are intercepted identically
  6. Editing drover-packet.bin dynamically takes effect on the next socket without restarting
"""

import os
import platform
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

PROBE_C = r"""
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

typedef int (*plugin_fn_t)(uint16_t port);

static void make_discovery(uint8_t pkt[74], uint8_t tag) {
    memset(pkt, tag, 74);
    pkt[0] = 0x00; pkt[1] = 0x01; pkt[2] = 0x00; pkt[3] = 0x46;
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    uint16_t port = (uint16_t)atoi(argv[1]);
    const char *plugin_path = argv[2];
    const char *packet_file = argv[3];

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);

    /* Case 1: sendto() twice on the same socket */
    int s1 = socket(AF_INET, SOCK_DGRAM, 0);
    if (s1 < 0) return 3;
    uint8_t pkt[74];
    make_discovery(pkt, 0x11);
    if (sendto(s1, pkt, 74, 0, (struct sockaddr *)&dst, sizeof(dst)) != 74) return 4;
    make_discovery(pkt, 0x12);
    if (sendto(s1, pkt, 74, 0, (struct sockaddr *)&dst, sizeof(dst)) != 74) return 5;
    close(s1);

    /* Case 2: sendmsg() with split iovecs */
    int s2 = socket(AF_INET, SOCK_DGRAM, 0);
    if (s2 < 0) return 6;
    make_discovery(pkt, 0x22);
    struct iovec iov[3] = {
        { pkt, 1 },
        { pkt + 1, 3 },
        { pkt + 4, 70 }
    };
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_name = &dst;
    msg.msg_namelen = sizeof(dst);
    msg.msg_iov = iov;
    msg.msg_iovlen = 3;
    if (sendmsg(s2, &msg, 0) != 74) return 7;
    close(s2);

    /* Case 3: dynamically update drover-packet.bin, then connected UDP send() */
    FILE *pf = fopen(packet_file, "wb");
    if (!pf) return 8;
    const char *new_payload = "RELOADED_PKT";
    fwrite(new_payload, 1, strlen(new_payload), pf);
    fclose(pf);

    int s3 = socket(AF_INET, SOCK_DGRAM, 0);
    if (s3 < 0) return 9;
    if (connect(s3, (struct sockaddr *)&dst, sizeof(dst)) != 0) return 10;
    make_discovery(pkt, 0x33);
    if (send(s3, pkt, 74, 0) != 74) return 11;
    close(s3);

    /* Case 4: dlopen()-ed module (simulates discord_voice.node / libdiscord_media_core) */
    void *h = dlopen(plugin_path, RTLD_NOW);
    if (!h) { fprintf(stderr, "dlopen failed: %s\n", dlerror()); return 12; }
    plugin_fn_t fn = (plugin_fn_t)dlsym(h, "plugin_send_discovery");
    if (!fn) return 13;
    if (fn(port) != 0) return 14;
    dlclose(h);

    return 0;
}
"""

PLUGIN_C = r"""
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int plugin_send_discovery(uint16_t port) {
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 1;
    uint8_t pkt[74];
    memset(pkt, 0x44, 74);
    pkt[0] = 0x00; pkt[1] = 0x01; pkt[2] = 0x00; pkt[3] = 0x46;
    ssize_t rc = sendto(fd, pkt, 74, 0, (struct sockaddr *)&dst, sizeof(dst));
    close(fd);
    return (rc == 74) ? 0 : 2;
}
"""


def main() -> int:
    if len(sys.argv) < 2:
        print("Usage: test_udp_integration.py <path/to/libdrover.so|dylib>", file=sys.stderr)
        return 2

    lib_path = str(Path(sys.argv[1]).resolve())
    is_macos = platform.system() == "Darwin"
    cc = "clang" if is_macos else os.environ.get("CC", "cc")

    with tempfile.TemporaryDirectory(prefix="drover-udp-test-") as td:
        td_p = Path(td)
        probe_c = td_p / "probe.c"
        plugin_c = td_p / "plugin.c"
        probe_bin = td_p / "Discord"
        plugin_bin = td_p / ("plugin.dylib" if is_macos else "plugin.so")
        ini_path = td_p / "drover.ini"
        pkt_path = td_p / "drover-packet.bin"

        probe_c.write_text(PROBE_C, encoding="utf-8")
        plugin_c.write_text(PLUGIN_C, encoding="utf-8")
        ini_path.write_text("[drover]\nproxy =\n", encoding="utf-8")
        pkt_path.write_bytes(b"INIT_PACKET_123")

        if is_macos:
            subprocess.run([cc, "-O2", "-dynamiclib", str(plugin_c), "-o", str(plugin_bin)], check=True)
            subprocess.run([cc, "-O2", str(probe_c), "-o", str(probe_bin)], check=True)
        else:
            subprocess.run([cc, "-O2", "-fPIC", "-shared", str(plugin_c), "-o", str(plugin_bin)], check=True)
            subprocess.run([cc, "-O2", str(probe_c), "-o", str(probe_bin), "-ldl"], check=True)

        srv = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        srv.bind(("127.0.0.1", 0))
        srv.settimeout(3.0)
        port = srv.getsockname()[1]

        received = []

        def collector():
            while len(received) < 17:
                try:
                    data, _ = srv.recvfrom(4096)
                    received.append((time.monotonic(), data))
                except socket.timeout:
                    break

        t = threading.Thread(target=collector, daemon=True)
        t.start()

        env = os.environ.copy()
        env["DROVER_CONFIG"] = str(ini_path)
        env["DROVER_PACKET"] = str(pkt_path)
        if is_macos:
            env["DYLD_INSERT_LIBRARIES"] = lib_path
        else:
            env["LD_PRELOAD"] = lib_path

        res = subprocess.run(
            [str(probe_bin), str(port), str(plugin_bin), str(pkt_path)],
            env=env,
            capture_output=True,
            text=True,
        )
        t.join(timeout=4.0)
        srv.close()

        if res.returncode != 0:
            print(f"Probe failed (rc={res.returncode}): {res.stderr}", file=sys.stderr)
            return 1

        payloads = [d for _, d in received]
        expected = [
            # Case 1: sendto #1 (prelude + 74-byte 0x11) + sendto #2 (no prelude, 74-byte 0x12)
            b"INIT_PACKET_123",
            b"\x00",
            b"\x01",
            b"\x00\x01\x00\x46" + bytes([0x11]) * 70,
            b"\x00\x01\x00\x46" + bytes([0x12]) * 70,
            # Case 2: sendmsg with split iovec
            b"INIT_PACKET_123",
            b"\x00",
            b"\x01",
            b"\x00\x01\x00\x46" + bytes([0x22]) * 70,
            # Case 3: dynamically reloaded drover-packet.bin + connected send()
            b"RELOADED_PKT",
            b"\x00",
            b"\x01",
            b"\x00\x01\x00\x46" + bytes([0x33]) * 70,
            # Case 4: dlopen()-ed plugin sendto()
            b"RELOADED_PKT",
            b"\x00",
            b"\x01",
            b"\x00\x01\x00\x46" + bytes([0x44]) * 70,
        ]

        if payloads != expected:
            print("UDP packet sequence mismatch!", file=sys.stderr)
            print(f"Expected ({len(expected)}): {[len(x) for x in expected]}", file=sys.stderr)
            print(f"Got      ({len(payloads)}): {[len(x) for x in payloads]}", file=sys.stderr)
            for idx, (e, g) in enumerate(zip(expected, payloads)):
                if e != g:
                    print(f"  First diff at #{idx}: expected={e[:20]!r} got={g[:20]!r}", file=sys.stderr)
                    break
            return 1

        # Verify ~50ms delay between 0x01 prelude packet and 74-byte discovery packet
        delay_ms = (received[3][0] - received[2][0]) * 1000.0
        if delay_ms < 35.0:
            print(f"Expected >=35ms delay after prelude, got {delay_ms:.1f}ms", file=sys.stderr)
            return 1

        print(f"[PASS] test_udp_integration (17/17 packets verified, prelude delay={delay_ms:.1f}ms)")
        return 0


if __name__ == "__main__":
    sys.exit(main())
