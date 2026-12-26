#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "env_helper.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool is_drover_preload_entry(const char *token, size_t tok_len, const char *lib_path) {
    if (tok_len == 0) {
        return false;
    }
    if (lib_path && lib_path[0] != '\0') {
        size_t lplen = strlen(lib_path);
        if (tok_len == lplen && memcmp(token, lib_path, lplen) == 0) {
            return true;
        }
    }
    /* Match basename libdrover.so / libdrover.dylib */
    const char *slash = NULL;
    for (size_t i = 0; i < tok_len; ++i) {
        if (token[i] == '/') {
            slash = token + i;
        }
    }
    const char *base = slash ? slash + 1 : token;
    size_t blen = tok_len - (size_t)(base - token);
    if ((blen == 12 && memcmp(base, "libdrover.so", 12) == 0) ||
        (blen == 15 && memcmp(base, "libdrover.dylib", 15) == 0)) {
        return true;
    }
    return false;
}

static char *strip_from_preload_value(const char *val, const char *lib_path, char sep) {
    size_t cap = strlen(val) + 1;
    char *out = (char *)malloc(cap);
    if (!out) {
        return NULL;
    }
    size_t out_len = 0;
    const char *p = val;
    while (*p) {
        while (*p == sep || *p == ' ') {
            p++;
        }
        if (!*p) {
            break;
        }
        const char *start = p;
        while (*p && *p != sep && *p != ' ') {
            p++;
        }
        size_t tlen = (size_t)(p - start);
        if (!is_drover_preload_entry(start, tlen, lib_path)) {
            if (out_len > 0) {
                out[out_len++] = sep;
            }
            memcpy(out + out_len, start, tlen);
            out_len += tlen;
        }
    }
    out[out_len] = '\0';
    return out;
}

static bool preload_contains_drover(const char *val, const char *lib_path, char sep) {
    const char *p = val;
    while (*p) {
        while (*p == sep || *p == ' ') {
            p++;
        }
        if (!*p) {
            break;
        }
        const char *start = p;
        while (*p && *p != sep && *p != ' ') {
            p++;
        }
        if (is_drover_preload_entry(start, (size_t)(p - start), lib_path)) {
            return true;
        }
    }
    return false;
}

char **drover_env_prepare_child(char *const envp[], const char *preload_var,
                                const char *lib_path, bool propagate) {
    if (!envp || !preload_var) {
        return NULL;
    }

    size_t count = 0;
    while (envp[count] != NULL) {
        count++;
    }

    char **res = (char **)calloc(count + 4, sizeof(char *));
    if (!res) {
        return NULL;
    }

    size_t pv_len = strlen(preload_var);
    char sep = ':';
    size_t out_idx = 0;
    bool saw_preload = false;

    for (size_t i = 0; i < count; ++i) {
        const char *entry = envp[i];
        if (!propagate && strncmp(entry, "DROVER_FORCE_ACTIVE=", 20) == 0) {
            continue;
        }

        if (strncmp(entry, preload_var, pv_len) == 0 && entry[pv_len] == '=') {
            saw_preload = true;
            const char *val = entry + pv_len + 1;
            if (propagate) {
                if (!lib_path || lib_path[0] == '\0' || preload_contains_drover(val, lib_path, sep)) {
                    res[out_idx] = strdup(entry);
                } else if (val[0] == '\0') {
                    size_t n = pv_len + 1 + strlen(lib_path) + 1;
                    res[out_idx] = (char *)malloc(n);
                    if (res[out_idx]) {
                        snprintf(res[out_idx], n, "%s=%s", preload_var, lib_path);
                    }
                } else {
                    size_t n = pv_len + 1 + strlen(lib_path) + 1 + strlen(val) + 1;
                    res[out_idx] = (char *)malloc(n);
                    if (res[out_idx]) {
                        snprintf(res[out_idx], n, "%s=%s:%s", preload_var, lib_path, val);
                    }
                }
                if (!res[out_idx]) {
                    drover_env_free(res);
                    return NULL;
                }
                out_idx++;
            } else {
                char *cleaned = strip_from_preload_value(val, lib_path, sep);
                if (!cleaned) {
                    drover_env_free(res);
                    return NULL;
                }
                if (cleaned[0] != '\0') {
                    size_t n = pv_len + 1 + strlen(cleaned) + 1;
                    res[out_idx] = (char *)malloc(n);
                    if (!res[out_idx]) {
                        free(cleaned);
                        drover_env_free(res);
                        return NULL;
                    }
                    snprintf(res[out_idx], n, "%s=%s", preload_var, cleaned);
                    out_idx++;
                }
                free(cleaned);
            }
            continue;
        }

        res[out_idx] = strdup(entry);
        if (!res[out_idx]) {
            drover_env_free(res);
            return NULL;
        }
        out_idx++;
    }

    if (propagate && !saw_preload && lib_path && lib_path[0] != '\0') {
        size_t n = pv_len + 1 + strlen(lib_path) + 1;
        res[out_idx] = (char *)malloc(n);
        if (!res[out_idx]) {
            drover_env_free(res);
            return NULL;
        }
        snprintf(res[out_idx], n, "%s=%s", preload_var, lib_path);
        out_idx++;
    }

    res[out_idx] = NULL;
    return res;
}

void drover_env_free(char **envp) {
    if (!envp) {
        return;
    }
    for (size_t i = 0; envp[i] != NULL; ++i) {
        free(envp[i]);
    }
    free(envp);
}
