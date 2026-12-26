#ifndef DROVER_CONFIG_H
#define DROVER_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool is_specified;
    bool is_http;
    bool is_socks5;
    bool is_auth;
    char prot[16];
    char login[256];
    char password[256];
    char host[256];
    uint16_t port;
    char http_env[1536];     /* http://[enc(login):enc(pass)@]host:port */
    char chrome_proxy[320];  /* <prot>://host:port */
    char basic_auth_hdr[1024]; /* Proxy-Authorization: Basic <base64> */
} DroverProxyConfig;

typedef struct {
    char config_path[1024];
    char config_dir[1024];
    char packet_path[1024];
    char raw_proxy[1024];
    DroverProxyConfig proxy;
} DroverConfig;

/* Parse a proxy URL string matching upstream Options.pas semantics. */
bool drover_proxy_parse(const char *url, DroverProxyConfig *out);

/* Load drover.ini from an explicit file path (for tests and CLI). */
bool drover_config_load_file(const char *ini_path, DroverConfig *out);

/* Auto-discover and load drover.ini (env var, user config dir, Discord dir, lib dir). */
void drover_config_load_default(DroverConfig *out, const char *lib_dir);

/* Resolve current drover-packet.bin path (checks env, config dir, Discord dir, lib dir). */
bool drover_config_resolve_packet_path(const DroverConfig *cfg, const char *lib_dir,
                                       char *out_path, size_t out_size);

/* Read raw environment variable directly from environ (bypasses hooked getenv). */
const char *drover_raw_getenv(const char *name);

/* Base64 encode (no line wrapping). Returns encoded length or 0 on overflow. */
size_t drover_base64_encode(const uint8_t *src, size_t src_len, char *dst, size_t dst_size);

#ifdef __cplusplus
}
#endif

#endif /* DROVER_CONFIG_H */
