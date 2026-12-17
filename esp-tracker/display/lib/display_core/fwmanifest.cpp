#include "fwmanifest.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Value of "key" after position `from` in a small JSON: "key": "text" or "key": number (no library needed)
static bool value(const char *json, const char *from, const char *key, char *out, size_t n)
{
    char k[24];
    snprintf(k, sizeof(k), "\"%s\"", key);
    const char *p = strstr(from ? from : json, k);
    if (!p) return false;
    p = strchr(p + strlen(k), ':');
    if (!p) return false;
    ++p;
    while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') ++p;
    size_t l = 0;
    if (*p == '"') {
        const char *e = strchr(p + 1, '"');
        if (!e) return false;
        l = (size_t)(e - p - 1);
        ++p;
    } else {
        while (isdigit((unsigned char)p[l])) ++l;
        if (!l) return false;
    }
    if (l >= n) return false;
    memcpy(out, p, l);
    out[l] = 0;
    return true;
}

bool fw_parse_manifest(const char *json, FwManifest *out)
{
    memset(out, 0, sizeof(*out));
    if (!json || !value(json, nullptr, "version", out->version, sizeof(out->version)) || !out->version[0]) return false;
    const char *ota = strstr(json, "\"ota\"");
    if (ota) {
        char sz[16] = "";
        value(json, ota, "md5", out->md5, sizeof(out->md5));
        if (value(json, ota, "size", sz, sizeof(sz))) out->size = atol(sz);
    }
    return true;
}
