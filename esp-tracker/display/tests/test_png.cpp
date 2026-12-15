// PNG tile -> card format, with the real PNGdec (make test-png PNGDEC=...).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tilemap.h"
#include "tileprep.h"

static long readAll(const char *p, unsigned char **out)
{
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    *out = (unsigned char *)malloc((size_t)n);
    if (fread(*out, 1, (size_t)n, f) != (size_t)n) n = -1;
    fclose(f);
    return n;
}

int main(int argc, char **argv)
{
    if (argc != 3) return 2;
    unsigned char *png, *expected;
    long n = readAll(argv[1], &png), m = readAll(argv[2], &expected);
    if (n <= 0 || m != TILE_BYTES) { printf("FAIL: test files\n"); return 1; }
    void *work = malloc(tilepng_work_size());
    static uint8_t raw[TILE_BYTES];
    const char *err;
    int fails = 0;
    if (!tilepng_decode(work, png, (int)n, raw, &err)) { printf("FAIL: decode: %s\n", err); return 1; }
    int diff = 0;
    for (int i = 0; i < TILE_BYTES; ++i) diff += raw[i] != expected[i];
    if (diff) { printf("FAIL: %d bytes differ from make_tiles.py's osm output\n", diff); ++fails; }
    // twice with the same work area (it is reused for every tile)
    memset(raw, 0, sizeof(raw));
    if (!tilepng_decode(work, png, (int)n, raw, &err) || memcmp(raw, expected, TILE_BYTES) != 0) { printf("FAIL: second decode\n"); ++fails; }
    // garbage and truncated data are refused
    unsigned char junk[100] = {1, 2, 3};
    if (tilepng_decode(work, junk, sizeof(junk), raw, &err)) { printf("FAIL: junk accepted\n"); ++fails; }
    if (tilepng_decode(work, png, (int)n / 2, raw, &err)) { printf("FAIL: truncated accepted\n"); ++fails; }
    printf("PNG tile: %ld bytes -> %d bytes, %s\n", n, TILE_BYTES, fails ? "FAILED" : "identical to make_tiles.py (theme osm)");
    return fails ? 1 : 0;
}
