#include "geosite.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static uint32_t state = 20261222;
static unsigned random_byte(void) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state & 255;
}
static void attempt(const char *path, const unsigned char *data, size_t n) {
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fwrite(data, 1, n, f) == n);
    assert(!fclose(f));
    gs_error e;
    gs_db *db = gs_open(path, &e);
    if (db) {
        gs_snapshot *s = gs_acquire(db);
        assert(gs_search(s, GS_ALL, "example.com", NULL, NULL, NULL, &e) >= -1);
        gs_release(s);
        gs_close(db);
    } else
        assert(e.message[0]);
}
int main(int argc, char **argv) {
    assert(argc == 2);
    char path[1200], source[1200];
    snprintf(path, sizeof(path), "%s/fuzz-input.dat", argv[1]);
    snprintf(source, sizeof(source), "%s/test.dat", argv[1]);
    FILE *f = fopen(source, "rb");
    assert(f);
    unsigned char original[4096], data[4096];
    size_t n = fread(original, 1, sizeof(original), f);
    assert(n && !ferror(f));
    fclose(f);
    for (size_t i = 0; i < n; i++)
        attempt(path, original, i);
    for (unsigned i = 0; i < 1000; i++) {
        memcpy(data, original, n);
        data[random_byte() % n] ^= (unsigned char)(1u << (random_byte() % 8));
        attempt(path, data, n);
    }
    for (unsigned i = 0; i < 2000; i++) {
        size_t length = random_byte();
        for (size_t j = 0; j < length; j++)
            data[j] = (unsigned char)random_byte();
        attempt(path, data, length);
    }
    puts("parser mutation smoke tests passed");
    return 0;
}
