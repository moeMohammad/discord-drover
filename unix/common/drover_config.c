#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "drover_config.h"
#include "drover_log.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

const char *drover_raw_getenv(const char *name) {
    extern char **environ;
    if (!environ || !name) {
        return NULL;
    }
    size_t nlen = strlen(name);
    for (char **e = environ; *e != NULL; ++e) {
        if (strncmp(*e, name, nlen) == 0 && (*e)[nlen] == '=') {
            return *e + nlen + 1;
        }
    }
    return NULL;
}

static bool file_exists_readable(const char *path) {
    struct stat st;
    return path && path[0] != '\0' && stat(path, &st) == 0 && S_ISREG(st.st_mode) &&
           access(path, R_OK) == 0;
}

static void trim_inplace(char *s) {
    if (!s) {
        return;
    }
    char *start = s;
    while (*start && isspace((unsigned char)*start)) {
        start++;
    }
    size_t len = strlen(start);
    while (len > 0 && isspace((unsigned char)start[len - 1])) {
        len--;
    }
    if (start != s) {
        memmove(s, start, len);
    }
    s[len] = '\0';
}

static void percent_encode_userinfo(const char *src, char *dst, size_t dst_size) {
    static const char HEX[] = "0123456789ABCDEF";
    if (!dst || dst_size == 0) {
        return;
    }
    size_t j = 0;
    for (size_t i = 0; src && src[i] != '\0'; ++i) {
        unsigned char b = (unsigned char)src[i];
        bool unreserved =
            (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') ||
            (b >= '0' && b <= '9') || b == '-' || b == '.' || b == '_' || b == '~';
        if (unreserved) {
            if (j + 1 >= dst_size) {
                break;
            }
            dst[j++] = (char)b;
        } else {
            if (j + 3 >= dst_size) {
                break;
            }
            dst[j++] = '%';
            dst[j++] = HEX[b >> 4];
            dst[j++] = HEX[b & 0x0F];
        }
    }
    dst[j] = '\0';
}

size_t drover_base64_encode(const uint8_t *src, size_t src_len, char *dst, size_t dst_size) {
    static const char B64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t needed = ((src_len + 2) / 3) * 4;
    if (!dst || dst_size <= needed) {
        return 0;
    }
    size_t i = 0, j = 0;
    while (i < src_len) {
        uint32_t a = src[i++];
        uint32_t b = (i < src_len) ? src[i++] : 0;
        uint32_t c = (i < src_len) ? src[i++] : 0;
        uint32_t triple = (a << 16) | (b << 8) | c;
        dst[j++] = B64[(triple >> 18) & 0x3F];
        dst[j++] = B64[(triple >> 12) & 0x3F];
        dst[j++] = B64[(triple >> 6) & 0x3F];
        dst[j++] = B64[triple & 0x3F];
    }
    size_t mod = src_len % 3;
    if (mod == 1) {
        dst[needed - 1] = '=';
        dst[needed - 2] = '=';
    } else if (mod == 2) {
        dst[needed - 1] = '=';
    }
    dst[needed] = '\0';
    return needed;
}

bool drover_proxy_parse(const char *url, DroverProxyConfig *out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (!url) {
        return false;
    }

    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", url);
    trim_inplace(buf);
    if (buf[0] == '\0') {
        return false;
    }

    /* Strip optional trailing slash */
    size_t blen = strlen(buf);
    if (blen > 0 && buf[blen - 1] == '/') {
        buf[--blen] = '\0';
    }

    const char *p = buf;
    const char *scheme_end = strstr(p, "://");
    if (scheme_end) {
        size_t slen = (size_t)(scheme_end - p);
        if (slen == 0 || slen >= sizeof(out->prot)) {
            return false;
        }
        for (size_t i = 0; i < slen; ++i) {
            if (!isalnum((unsigned char)p[i])) {
                return false;
            }
            out->prot[i] = (char)tolower((unsigned char)p[i]);
        }
        out->prot[slen] = '\0';
        p = scheme_end + 3;
    } else {
        snprintf(out->prot, sizeof(out->prot), "http");
    }

    if (strcmp(out->prot, "https") == 0) {
        snprintf(out->prot, sizeof(out->prot), "http");
    }
    if (strcmp(out->prot, "http") != 0 && strcmp(out->prot, "socks5") != 0) {
        memset(out, 0, sizeof(*out));
        return false;
    }

    /* Optional user:pass@ before host:port (use last '@' in case password contains '@') */
    const char *at = strrchr(p, '@');
    const char *hostport = p;
    if (at) {
        const char *colon = memchr(p, ':', (size_t)(at - p));
        if (!colon || colon == p || colon + 1 >= at) {
            memset(out, 0, sizeof(*out));
            return false;
        }
        size_t ulen = (size_t)(colon - p);
        size_t plen = (size_t)(at - (colon + 1));
        if (ulen >= sizeof(out->login) || plen >= sizeof(out->password)) {
            memset(out, 0, sizeof(*out));
            return false;
        }
        memcpy(out->login, p, ulen);
        out->login[ulen] = '\0';
        memcpy(out->password, colon + 1, plen);
        out->password[plen] = '\0';
        trim_inplace(out->login);
        trim_inplace(out->password);
        hostport = at + 1;
    }

    /* Parse host:port (supports [ipv6]:port) */
    const char *port_sep = NULL;
    if (hostport[0] == '[') {
        const char *rb = strchr(hostport, ']');
        if (!rb || rb[1] != ':') {
            memset(out, 0, sizeof(*out));
            return false;
        }
        port_sep = rb + 1;
    } else {
        port_sep = strrchr(hostport, ':');
        if (!port_sep) {
            memset(out, 0, sizeof(*out));
            return false;
        }
        /* Reject unbracketed multi-colon host */
        if (memchr(hostport, ':', (size_t)(port_sep - hostport)) != NULL) {
            memset(out, 0, sizeof(*out));
            return false;
        }
    }

    size_t hlen = (size_t)(port_sep - hostport);
    if (hlen == 0 || hlen >= sizeof(out->host)) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    memcpy(out->host, hostport, hlen);
    out->host[hlen] = '\0';
    trim_inplace(out->host);
    if (out->host[0] == '\0' || strchr(out->host, '/') != NULL || strchr(out->host, ' ') != NULL) {
        memset(out, 0, sizeof(*out));
        return false;
    }

    const char *port_str = port_sep + 1;
    if (*port_str == '\0') {
        memset(out, 0, sizeof(*out));
        return false;
    }
    for (const char *q = port_str; *q; ++q) {
        if (!isdigit((unsigned char)*q)) {
            memset(out, 0, sizeof(*out));
            return false;
        }
    }
    long port_val = strtol(port_str, NULL, 10);
    if (port_val < 1 || port_val > 65535) {
        memset(out, 0, sizeof(*out));
        return false;
    }

    out->port = (uint16_t)port_val;
    out->is_specified = true;
    out->is_http = (strcmp(out->prot, "http") == 0);
    out->is_socks5 = (strcmp(out->prot, "socks5") == 0);
    out->is_auth = (out->login[0] != '\0' && out->password[0] != '\0');

    /* Format HTTP env string: http://[enc(login):enc(pass)@]host:port
     * Note: Matches upstream FormatToHttpEnv() — always uses http:// so
     * clients that only speak HTTP CONNECT talk to our translator when SOCKS5 is configured. */
    if (out->is_auth && out->is_http) {
        char enc_u[512], enc_p[512];
        percent_encode_userinfo(out->login, enc_u, sizeof(enc_u));
        percent_encode_userinfo(out->password, enc_p, sizeof(enc_p));
        snprintf(out->http_env, sizeof(out->http_env), "http://%s:%s@%s:%u",
                 enc_u, enc_p, out->host, (unsigned)out->port);
    } else {
        snprintf(out->http_env, sizeof(out->http_env), "http://%s:%u",
                 out->host, (unsigned)out->port);
    }

    snprintf(out->chrome_proxy, sizeof(out->chrome_proxy), "%s://%s:%u",
             out->prot, out->host, (unsigned)out->port);

    if (out->is_auth) {
        char creds[520];
        int clen = snprintf(creds, sizeof(creds), "%s:%s", out->login, out->password);
        if (clen > 0 && (size_t)clen < sizeof(creds)) {
            char b64[720];
            if (drover_base64_encode((const uint8_t *)creds, (size_t)clen, b64, sizeof(b64)) > 0) {
                snprintf(out->basic_auth_hdr, sizeof(out->basic_auth_hdr),
                         "Proxy-Authorization: Basic %s", b64);
            }
        }
    }

    return true;
}

static void dirname_of(const char *path, char *out_dir, size_t out_size) {
    if (!path || !out_dir || out_size == 0) {
        return;
    }
    const char *slash = strrchr(path, '/');
    if (!slash) {
        snprintf(out_dir, out_size, ".");
        return;
    }
    size_t len = (size_t)(slash - path);
    if (len == 0) {
        snprintf(out_dir, out_size, "/");
        return;
    }
    if (len >= out_size) {
        len = out_size - 1;
    }
    memcpy(out_dir, path, len);
    out_dir[len] = '\0';
}

bool drover_config_load_file(const char *ini_path, DroverConfig *out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (!ini_path || !file_exists_readable(ini_path)) {
        return false;
    }

    FILE *f = fopen(ini_path, "r");
    if (!f) {
        return false;
    }

    snprintf(out->config_path, sizeof(out->config_path), "%s", ini_path);
    dirname_of(ini_path, out->config_dir, sizeof(out->config_dir));

    char line[1024];
    bool in_drover_section = false;
    while (fgets(line, sizeof(line), f)) {
        trim_inplace(line);
        if (line[0] == '\0' || line[0] == ';' || line[0] == '#') {
            continue;
        }
        if (line[0] == '[') {
            char *rb = strchr(line, ']');
            if (rb) {
                *rb = '\0';
                char *sec = line + 1;
                trim_inplace(sec);
                in_drover_section = (strcasecmp(sec, "drover") == 0);
            }
            continue;
        }
        if (!in_drover_section) {
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) {
            continue;
        }
        *eq = '\0';
        char *key = line;
        char *val = eq + 1;
        trim_inplace(key);
        trim_inplace(val);

        /* Strip optional inline comment preceded by whitespace */
        for (char *c = val; *c; ++c) {
            if ((*c == ';' || *c == '#') && c > val && isspace((unsigned char)c[-1])) {
                *c = '\0';
                trim_inplace(val);
                break;
            }
        }
        /* Strip matching quotes */
        size_t vlen = strlen(val);
        if (vlen >= 2 && ((val[0] == '"' && val[vlen - 1] == '"') ||
                          (val[0] == '\'' && val[vlen - 1] == '\''))) {
            val[vlen - 1] = '\0';
            val++;
        }

        if (strcasecmp(key, "proxy") == 0) {
            snprintf(out->raw_proxy, sizeof(out->raw_proxy), "%s", val);
            drover_proxy_parse(val, &out->proxy);
        }
    }

    fclose(f);
    return true;
}

static void build_default_search_dirs(const char *lib_dir, char dirs[][1024], size_t *count, size_t max_dirs) {
    *count = 0;
    const char *home = drover_raw_getenv("HOME");
#ifdef __APPLE__
    if (home && home[0] != '\0' && *count < max_dirs) {
        snprintf(dirs[(*count)++], 1024, "%s/Library/Application Support/discord-drover", home);
    }
    if (home && home[0] != '\0' && *count < max_dirs) {
        snprintf(dirs[(*count)++], 1024, "%s/Library/Application Support/discord", home);
    }
#else
    const char *xdg = drover_raw_getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0] != '\0' && *count < max_dirs) {
        snprintf(dirs[(*count)++], 1024, "%s/discord-drover", xdg);
    } else if (home && home[0] != '\0' && *count < max_dirs) {
        snprintf(dirs[(*count)++], 1024, "%s/.config/discord-drover", home);
    }
    if (xdg && xdg[0] != '\0' && *count < max_dirs) {
        snprintf(dirs[(*count)++], 1024, "%s/discord", xdg);
    } else if (home && home[0] != '\0' && *count < max_dirs) {
        snprintf(dirs[(*count)++], 1024, "%s/.config/discord", home);
    }
#endif
    if (lib_dir && lib_dir[0] != '\0' && *count < max_dirs) {
        snprintf(dirs[(*count)++], 1024, "%s", lib_dir);
    }
}

void drover_config_load_default(DroverConfig *out, const char *lib_dir) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));

    const char *env_cfg = drover_raw_getenv("DROVER_CONFIG");
    if (env_cfg && env_cfg[0] != '\0' && drover_config_load_file(env_cfg, out)) {
        drover_config_resolve_packet_path(out, lib_dir, out->packet_path, sizeof(out->packet_path));
        return;
    }

    char dirs[8][1024];
    size_t ndirs = 0;
    build_default_search_dirs(lib_dir, dirs, &ndirs, 8);

    char candidate[1200];
    for (size_t i = 0; i < ndirs; ++i) {
        snprintf(candidate, sizeof(candidate), "%.1023s/drover.ini", dirs[i]);
        if (drover_config_load_file(candidate, out)) {
            drover_config_resolve_packet_path(out, lib_dir, out->packet_path, sizeof(out->packet_path));
            return;
        }
    }

    /* No drover.ini found: default to Direct mode (UDP bypass only) */
    if (ndirs > 0) {
        snprintf(out->config_dir, sizeof(out->config_dir), "%s", dirs[0]);
    }
    drover_config_resolve_packet_path(out, lib_dir, out->packet_path, sizeof(out->packet_path));
}

bool drover_config_resolve_packet_path(const DroverConfig *cfg, const char *lib_dir,
                                       char *out_path, size_t out_size) {
    if (!out_path || out_size == 0) {
        return false;
    }
    out_path[0] = '\0';

    const char *env_pkt = drover_raw_getenv("DROVER_PACKET");
    if (env_pkt && env_pkt[0] != '\0' && file_exists_readable(env_pkt)) {
        snprintf(out_path, out_size, "%s", env_pkt);
        return true;
    }

    char candidate[1200];
    if (cfg && cfg->config_dir[0] != '\0') {
        snprintf(candidate, sizeof(candidate), "%.1023s/drover-packet.bin", cfg->config_dir);
        if (file_exists_readable(candidate)) {
            snprintf(out_path, out_size, "%s", candidate);
            return true;
        }
    }

    char dirs[8][1024];
    size_t ndirs = 0;
    build_default_search_dirs(lib_dir, dirs, &ndirs, 8);
    for (size_t i = 0; i < ndirs; ++i) {
        snprintf(candidate, sizeof(candidate), "%.1023s/drover-packet.bin", dirs[i]);
        if (file_exists_readable(candidate)) {
            snprintf(out_path, out_size, "%s", candidate);
            return true;
        }
    }

    return false;
}
