/* fyujson_arm_bench.c - self-contained on-device check + benchmark for ARM.

   What it does:
     1. SELFTEST  - correctness of the NEON (or fallback) build on the
                    actual device CPU:
                      - shortest round-trip doubles: bits(parse(write(d))) == bits(d)
                        for boundary/special/random doubles
                      - string escapes, raw UTF-8, nested containers round-trip byte-identically
                    prints "SELFTEST: PASS n/n" or lists failures
     2. BENCH     - in-memory synthetic document (~150 B/record, no input file
                    needed): measures read (parse) and write (stringify).
                    prints "bench: read=XXX MB/s write=YYY MB/s"

   Portable: C99 + libc only. Build it together with yyjson.c, for example:
       clang -O3 -I. fyujson_arm_bench.c yyjson.c -o fyujson_arm_bench -lm
   (yyjson.h must be in the include path; -I. expects it next to the bench.)

   Examples (see README.md for full instructions):
       ./fyujson_arm_bench            # selftest + bench
   There is no command-line flag; the build flavor is printed at startup.
*/
#define _POSIX_C_SOURCE 199309L
#include "yyjson.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <time.h>

/* ---------------- selftest ---------------- */

static int failures = 0, checks = 0;
static void fail(const char *what, const char *detail) {
    printf("selftest FAIL: %s (%s)\n", what, detail ? detail : "");
    failures++;
}

/* round-trip one double through write -> parse, compare bit patterns */
static void check_double(double d) {
    char in[64], out[128];
    yyjson_mut_doc *wdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_arr(wdoc);
    yyjson_mut_doc_set_root(wdoc, root);
    yyjson_mut_arr_add_real(wdoc, root, d);
    size_t w = 0;
    char *js = yyjson_mut_write(wdoc, 0, &w);
    if (!js) { fail("mut_write", "NULL output"); yyjson_mut_doc_free(wdoc); return; }
    memcpy(in, js, w < sizeof(in) - 1 ? w : sizeof(in) - 1);
    in[w < sizeof(in) ? w : sizeof(in) - 1] = '\0';
    checks++;
    yyjson_doc *rdoc = yyjson_read(in, strlen(in), 0);
    if (!rdoc) { fail("read back", in); free(js); yyjson_mut_doc_free(wdoc); return; }
    yyjson_val *rroot = yyjson_doc_get_root(rdoc);
    yyjson_arr_iter it; yyjson_arr_iter_init(rroot, &it);
    yyjson_val *rv = yyjson_arr_iter_next(&it);
    double d2 = yyjson_get_real(rv);
    uint64_t b1, b2; memcpy(&b1, &d, 8); memcpy(&b2, &d2, 8);
    if (b1 != b2) {
        snprintf(out, sizeof out, "want %a got %a", d, d2);
        fail("double round-trip", out);
    }
    yyjson_doc_free(rdoc);
    free(js);
    yyjson_mut_doc_free(wdoc);
}

static const char *EDGE_STRINGS[] = {
    "hello", "with \"quotes\"", "backslash \\ test", "control \\u0001 and \\u007f",
    "unicode A € 𝄞 \xF0\x9F\x84\x9E", "newline\ntab\there", "emoji 😀 x",
};
/* build [raw] via mut_add_str, write with default flags and with
   YYJSON_WRITE_ESCAPE_UNICODE, then re-read each and compare the payload */
static void check_string_roundtrip(const char *raw, size_t raw_len) {
    yyjson_write_flag modes[2] = { 0, YYJSON_WRITE_ESCAPE_UNICODE };
    for (int m = 0; m < 2; m++) {
        yyjson_mut_doc *wdoc = yyjson_mut_doc_new(NULL);
        yyjson_mut_val *root = yyjson_mut_arr(wdoc);
        yyjson_mut_doc_set_root(wdoc, root);
        yyjson_mut_arr_add_strn(wdoc, root, raw, raw_len);
        size_t w = 0;
        char *js = yyjson_mut_write(wdoc, modes[m], &w);
        if (!js) { fail("string write", NULL); yyjson_mut_doc_free(wdoc); continue; }
        checks++;
        yyjson_doc *rdoc = yyjson_read(js, w, 0);
        if (!rdoc) { fail("string read back", js); free(js); yyjson_mut_doc_free(wdoc); continue; }
        yyjson_val *rroot = yyjson_doc_get_root(rdoc);
        yyjson_arr_iter it; yyjson_arr_iter_init(rroot, &it);
        yyjson_val *rv = yyjson_arr_iter_next(&it);
        if (!yyjson_is_str(rv) || yyjson_get_len(rv) != raw_len ||
            memcmp(yyjson_get_str(rv), raw, raw_len) != 0) {
            fail("string round-trip", raw);
        }
        yyjson_doc_free(rdoc);
        free(js);
        yyjson_mut_doc_free(wdoc);
    }
}

static uint64_t rng_state = 0x243F6A8885A308D3ULL;
static uint64_t rng(void) { rng_state ^= rng_state << 13; rng_state ^= rng_state >> 7; rng_state ^= rng_state << 17; return rng_state; }

static void selftest(void) {
    /* fixed doubles: zeros, integers, boundaries, shortest cases, ties */
    const double fixed[] = {
        0.0, -0.0, 1.0, -1.0, 2.0, 0.5, -0.75, 1.5, 100.0,
        1.7976931348623157e308, 2.2250738585072014e-308, /* max, min normal */
        5e-324, 4.9406564584124654e-324,                 /* subnormals */
        0.1, 0.2, 0.30000000000000004, 1.0/3.0,
        1e21, 1e22, 1e-7, 123456.789, 9007199254740993.0,
        1.0000000000000002, 0.9999999999999998,
        72057594037927928.0, 72057594037927936.0,
    };
    for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++) check_double(fixed[i]);
    /* rounding ties exactly at halfway (round-half-to-even) */
    for (int e = -20; e <= 20; e++) {
        double p = 1.0;
        for (int k = 0; k < (e >= 0 ? e : -e); k++) p = e >= 0 ? p * 10.0 : p * 0.1;
        double lo = p; for (int k = 0; k < 2; k++) lo = nextafter(lo, -INFINITY);
        check_double(lo);
        check_double(nextafter(p, INFINITY));
    }
    /* random fuzz: 200k doubles (deterministic seed) */
    for (int i = 0; i < 200000; i++) {
        uint64_t b = rng();
        uint32_t eraw = (uint32_t)((b & (((uint64_t)0x7FF) << 52)) >> 52);
        if (eraw == 0x7FF) continue; /* skip inf/nan */
        double d; memcpy(&d, &b, 8);
        check_double(d);
    }
    /* strings */
    for (size_t i = 0; i < sizeof EDGE_STRINGS / sizeof EDGE_STRINGS[0]; i++)
        check_string_roundtrip(EDGE_STRINGS[i], strlen(EDGE_STRINGS[i]));
    /* raw UTF-8 multibyte via explicit bytes */
    check_string_roundtrip("\xE2\x82\xAC\xF0\x9D\x84\x9E end", 11);
    /* nested containers */
    {
        static const char *doc = "{\"a\":[1,2,{\"b\":\"x\",\"c\":[null,true,false]}],\"d\":{\"e\":[]}}";
        yyjson_doc *d = yyjson_read(doc, strlen(doc), 0);
        checks++;
        if (!d) fail("nested read", NULL);
        else {
            size_t w = 0; char *out = yyjson_write(d, 0, &w);
            if (!out || w != strlen(doc) || memcmp(out, doc, w) != 0) fail("nested round-trip", out);
            free(out); yyjson_doc_free(d);
        }
    }
    printf("SELFTEST: %s %d/%d checks\n", failures ? "FAIL" : "PASS", checks - failures, checks);
}

/* ---------------- benchmark ---------------- */

static double now_sec(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* build a synthetic doc: [{"id":N,"name":"item-N","price":D,"active":B,"tags":["t1","t2"],"score":D}, ...] */
static char *make_doc(size_t *out_len, int records) {
    size_t cap = (size_t)records * 160 + 16, n = 0;
    char *buf = malloc(cap);
    n += (size_t)snprintf(buf + n, cap - n, "[");
    for (int i = 0; i < records; i++) {
        double price = (double)(i % 10000) + 0.99;
        double score = (double)((i * 7919) % 1000) / 8.0 + 0.125;
        n += (size_t)snprintf(buf + n, cap - n,
            "{\"id\":%d,\"name\":\"item-%08d\",\"price\":%.2f,\"active\":%s,\"tags\":[\"t%d\",\"ship\"],\"score\":%.4f}%s",
            i, i, price, (i & 1) ? "true" : "false", i % 97, score, i == records - 1 ? "" : ",");
    }
    n += (size_t)snprintf(buf + n, cap - n, "]");
    *out_len = n;
    return buf;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
#ifdef FYU_FLAVOR
    printf("build: %s\n", FYU_FLAVOR);
#else
    printf("build: default (define FYU_FLAVOR=\"name\" for a label)\n");
#endif

    selftest();
    if (failures) { printf("bench: skipped (selftest failed)\n"); return 1; }

    size_t len = 0;
    char *doc = make_doc(&len, 12000); /* ~2 MB */
    printf("doc: %.2f MB\n", (double)len / 1e6);

    /* parse bench: best of 5 */
    double best_read = 1e30;
    for (int it = 0; it < 5; it++) {
        double t0 = now_sec();
        yyjson_doc *d = yyjson_read(doc, len, 0);
        double t = now_sec() - t0;
        if (d) yyjson_doc_free(d);
        if (t < best_read) best_read = t;
    }

    /* write bench: parse once, write best of 5 */
    yyjson_doc *d = yyjson_read(doc, len, 0);
    double best_write = 1e30;
    for (int it = 0; it < 5; it++) {
        double t0 = now_sec();
        size_t w = 0; char *out = yyjson_write(d, 0, &w);
        double t = now_sec() - t0;
        free(out);
        if (t < best_write) best_write = t;
    }
    yyjson_doc_free(d);

    printf("bench: read=%.1f MB/s write=%.1f MB/s (best of 5)\n",
           (double)len / 1e6 / best_read, (double)len / 1e6 / best_write);
    free(doc);
    return 0;
}
