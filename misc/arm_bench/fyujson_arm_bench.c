/* fyujson_arm_bench.c - self-contained on-device check + benchmark for ARM.

   What it does:
     1. SELFTEST  - correctness of the NEON (or fallback) build on the
                    actual device CPU:
                      - shortest round-trip doubles: bits(parse(write(d))) == bits(d)
                        for boundary/special/random doubles
                      - string escapes, raw UTF-8, nested containers round-trip byte-identically
                    prints "SELFTEST: PASS n/n" or lists failures
     2. BENCH     - in-memory synthetic documents (no input file needed), one
                    per access pattern, so you can see where the SIMD fast
                    paths help and where they do not:
                      mixed      - numbers + short strings (minified)
                      whitespace - the same data pretty-printed (space skipping)
                      longstr    - 200-byte ASCII strings (string scanning)
                      escapes    - strings full of \" \\ \n escapes (unescaping)
                      unicode    - multi-byte UTF-8 strings (validation + copy)
                      numbers    - arrays of doubles (number reader/writer)
                    prints one "case <name>: read=X write=Y MB/s" line each,
                    then a total. Use the *_scalar binary for the baseline.

   Portable: C99 + libc only. Build it together with yyjson.c, for example:
       clang -O3 -I../../src fyujson_arm_bench.c ../../src/yyjson.c -o fyujson_arm_bench -lm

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
#include <stdarg.h>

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
    yyjson_doc_free(rdoc); free(js); yyjson_mut_doc_free(wdoc);
}

/* string round-trip through write -> parse, compare bytes */
static void check_string_roundtrip(const char *s, size_t n) {
    char expect[512];
    if (n >= sizeof(expect)) return;
    memcpy(expect, s, n); expect[n] = '\0';
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_strn(doc, s, n);
    yyjson_mut_doc_set_root(doc, root);
    size_t w = 0;
    char *js = yyjson_mut_write(doc, 0, &w);
    checks++;
    if (!js) { fail("string write", s); yyjson_mut_doc_free(doc); return; }
    yyjson_doc *rdoc = yyjson_read(js, w, 0);
    if (!rdoc) { fail("string read", js); }
    else {
        yyjson_val *v = yyjson_doc_get_root(rdoc);
        size_t len = 0;
        const char *got = yyjson_get_str(v);
        if (!got) fail("string type", js);
        else {
            len = yyjson_get_len(v);
            if (len != n || memcmp(got, expect, n) != 0) fail("string round-trip", js);
        }
        yyjson_doc_free(rdoc);
    }
    free(js); yyjson_mut_doc_free(doc);
}

static const char *EDGE_STRINGS[] = {
    "", "a", "hello", "\"quoted\"", "back\\slash", "line\nbreak", "tab\there",
    "ctrl-\x01-\x1f", "\xC3\xA9", "日本語", "emoji \xF0\x9F\x98\x80 end",
};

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

typedef struct { char *dat; size_t len; const char *name; } doc_t;

static void doc_free(doc_t *d) { free(d->dat); d->dat = NULL; d->len = 0; }

/* Append with bounds check; growth is pre-sized by the caller. */
static void app(doc_t *d, size_t cap, const char *fmt, ...) {
    va_list ap;
    if (d->len >= cap) return;
    va_start(ap, fmt);
    d->len += (size_t)vsnprintf(d->dat + d->len, cap - d->len, fmt, ap);
    va_end(ap);
}

/* mixed: numbers + short strings, minified - the "typical API payload" shape */
static doc_t doc_mixed(int records) {
    doc_t d; d.name = "mixed"; d.len = 0;
    size_t cap = (size_t)records * 160 + 16;
    d.dat = malloc(cap);
    app(&d, cap, "[");
    for (int i = 0; i < records; i++) {
        double price = (double)(i % 10000) + 0.99;
        double score = (double)((i * 7919) % 1000) / 8.0 + 0.125;
        app(&d, cap,
            "{\"id\":%d,\"name\":\"item-%08d\",\"price\":%.2f,\"active\":%s,"
            "\"tags\":[\"t%d\",\"ship\"],\"score\":%.4f}%s",
            i, i, price, (i & 1) ? "true" : "false", i % 97, score,
            i == records - 1 ? "" : ",");
    }
    app(&d, cap, "]");
    return d;
}

/* longstr: 200-byte ASCII strings, exercises the vectorized string scanner */
static doc_t doc_longstr(int records) {
    doc_t d; d.name = "longstr"; d.len = 0;
    size_t cap = (size_t)records * 260 + 16;
    d.dat = malloc(cap);
    app(&d, cap, "[");
    for (int i = 0; i < records; i++) {
        app(&d, cap, "{\"id\":%d,\"text\":\"", i);
        unsigned s = (unsigned)i * 2654435761u;
        for (int k = 0; k < 200; k++) {
            s = s * 1103515245u + 12345u;
            char c = (char)('a' + (s >> 16) % 26);
            if (d.len < cap) d.dat[d.len++] = c;
        }
        app(&d, cap, "\"}%s", i == records - 1 ? "" : ",");
    }
    app(&d, cap, "]");
    return d;
}

/* escapes: strings dense with \" \\ \n \t, all valid JSON, exercises unescaping */
static doc_t doc_escapes(int records) {
    doc_t d; d.name = "escapes"; d.len = 0;
    size_t cap = (size_t)records * 300 + 16;
    d.dat = malloc(cap);
    app(&d, cap, "[");
    for (int i = 0; i < records; i++) {
        app(&d, cap,
            "{\"id\":%d,\"t\":\"quote:\\\" back\\\\ line:\\n tab:\\t "
            "ctrl:\\u0001 end-%d\"}%s",
            i, i, i == records - 1 ? "" : ",");
    }
    app(&d, cap, "]");
    return d;
}

/* unicode: multi-byte UTF-8 strings, exercises UTF-8 validation + copy */
static doc_t doc_unicode(int records) {
    doc_t d; d.name = "unicode"; d.len = 0;
    size_t cap = (size_t)records * 300 + 16;
    d.dat = malloc(cap);
    app(&d, cap, "[");
    for (int i = 0; i < records; i++) {
        app(&d, cap,
            "{\"id\":%d,\"city\":\"\xD0\x92\xD0\xBE\xD0\xBB\xD0\xB3\xD0\xBE"
            "\xD0\xB4\xD0\xBE\xD0\xBD\xD1\x81\xD0\xBA\","
            "\"note\":\"\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xF0\x9F\x98\x80 "
            "%04d\"}%s",
            i, i, i == records - 1 ? "" : ",");
    }
    app(&d, cap, "]");
    return d;
}

/* numbers: arrays of doubles, exercises the number reader and FP writer */
static doc_t doc_numbers(int records, int per) {
    doc_t d; d.name = "numbers"; d.len = 0;
    size_t cap = (size_t)records * (size_t)per * 24 + 16;
    d.dat = malloc(cap);
    app(&d, cap, "[");
    unsigned s = 12345;
    for (int i = 0; i < records; i++) {
        app(&d, cap, "[");
        for (int k = 0; k < per; k++) {
            s = s * 1103515245u + 12345u;
            double v = (double)(s >> 8) / 1000.0 - 1000.0;
            app(&d, cap, "%.6f%s", v, k == per - 1 ? "" : ",");
        }
        app(&d, cap, "]%s", i == records - 1 ? "" : ",");
    }
    app(&d, cap, "]");
    return d;
}

/* Reusable output arena: grows once to the needed size, then just resets a
   cursor, so repeated stringify calls do not pay for malloc/free. */
typedef struct { char *buf; size_t cap, used; } bench_arena;

static void *bench_arena_malloc(void *ctx, size_t size) {
    bench_arena *a = (bench_arena *)ctx;
    size = (size + 63u) & ~(size_t)63u;
    if (a->used + size > a->cap) {
        size_t ncap = (a->cap ? a->cap * 2 : 1u << 16);
        while (ncap < a->used + size) ncap *= 2;
        {
            char *nb = (char *)realloc(a->buf, ncap);
            if (!nb) return NULL;
            a->buf = nb;
            a->cap = ncap;
        }
    }
    {
        void *p = a->buf + a->used;
        a->used += size;
        return p;
    }
}
static void *bench_arena_realloc(void *ctx, void *ptr, size_t old_size, size_t size) {
    bench_arena *a = (bench_arena *)ctx;
    void *p;
    if ((char *)ptr + ((old_size + 63u) & ~(size_t)63u) == a->buf + a->used) {
        /* last allocation: shrink/grow in place */
        size_t new_used = (size_t)((char *)ptr - a->buf) + ((size + 63u) & ~(size_t)63u);
        if (new_used > a->cap) {
            size_t ncap = a->cap * 2;
            char *nb;
            while (ncap < new_used) ncap *= 2;
            nb = (char *)realloc(a->buf, ncap);
            if (!nb) return NULL;
            a->buf = nb;
            a->cap = ncap;
        }
        a->used = new_used;
        return ptr;
    }
    p = bench_arena_malloc(a, size);
    if (p && ptr) memcpy(p, ptr, old_size < size ? old_size : size);
    return p;
}
static void bench_arena_free(void *ctx, void *ptr) {
    bench_arena *a = (bench_arena *)ctx;
    (void)ptr;
    (void)a; /* bump allocator: freed on reset / destroy */
}

typedef struct { double read_mbs, write_mbs; size_t len; } res_t;

/* Best-of-N parse + stringify for one document. */
static res_t bench_doc(const doc_t *d, int iters) {
    res_t r; r.len = d->len; r.read_mbs = r.write_mbs = 0.0;
    double best_read = 1e30, best_write = 1e30;
    yyjson_doc *parsed = NULL;
    for (int it = 0; it < iters; it++) {
        double t0 = now_sec();
        yyjson_doc *p = yyjson_read(d->dat, d->len, 0);
        double t = now_sec() - t0;
        if (!p) return r;
        if (t < best_read) best_read = t;
        if (it == iters - 1) parsed = p; else yyjson_doc_free(p);
    }
    /* yyjson_write() mallocs a fresh buffer on every call; for multi-MB
       documents that allocation dominates the measurement. Reuse one buffer
       through a simple ctx allocator so the numbers reflect the writer. */
    {
        bench_arena wa;
        yyjson_alc alc;
        size_t wgot = 0;
        char *wbuf = NULL;
        wa.buf = NULL; wa.cap = wa.used = 0;
        alc.malloc = bench_arena_malloc;
        alc.realloc = bench_arena_realloc;
        alc.free = bench_arena_free;
        alc.ctx = &wa;
        alc.malloc(&wa, 1);            /* force the first (and only) big alloc */
        if (wa.buf) {
            for (int it = 0; it < iters; it++) {
                double t0;
                wa.used = 0;
                t0 = now_sec();
                yyjson_write_opts(parsed, 0, &alc, &wgot, NULL);
                {
                    double t = now_sec() - t0;
                    if (t < best_write) best_write = t;
                }
            }
        } else {
            best_write = 1e30;
        }
        free(wa.buf);
        (void)wbuf;
    }
    yyjson_doc_free(parsed);
    r.read_mbs = (double)d->len / 1e6 / best_read;
    r.write_mbs = (double)d->len / 1e6 / best_write;
    return r;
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

    doc_t mixed = doc_mixed(12000);
    doc_t longstr = doc_longstr(6000);
    doc_t escapes = doc_escapes(7000);
    doc_t unicode = doc_unicode(7000);
    doc_t numbers = doc_numbers(2000, 12);

    /* pretty-printed variant of `mixed` exercises the whitespace skipper */
    doc_t pretty; pretty.name = "whitespace"; pretty.dat = NULL; pretty.len = 0;
    {
        yyjson_doc *p = yyjson_read(mixed.dat, mixed.len, 0);
        if (p) {
            size_t w = 0;
            pretty.dat = yyjson_write(p, YYJSON_WRITE_PRETTY, &w);
            pretty.len = w;
            yyjson_doc_free(p);
        }
    }

    const doc_t *docs[] = { &mixed, &pretty, &longstr, &escapes, &unicode, &numbers };
    const char *names[] = { "mixed", "whitespace", "longstr", "escapes", "unicode", "numbers" };
    int ndocs = (int)(sizeof docs / sizeof docs[0]);

    printf("%-11s %8s %10s %10s\n", "case", "size", "read MB/s", "write MB/s");
    double total_bytes = 0, total_read = 0, total_write = 0;
    for (int i = 0; i < ndocs; i++) {
        if (!docs[i]->dat) continue;
        if (!yyjson_read(docs[i]->dat, docs[i]->len, 0)) {
            printf("%-11s %7.2fM  INVALID DOCUMENT (generator bug)\n",
                   names[i], (double)docs[i]->len / 1e6);
            continue;
        }
        res_t r = bench_doc(docs[i], 5);
        printf("%-11s %7.2fM %10.1f %10.1f\n", names[i], (double)r.len / 1e6, r.read_mbs, r.write_mbs);
        if (r.read_mbs <= 0 || r.write_mbs <= 0) continue;
        total_bytes += (double)r.len;
        total_read += (double)r.len / 1e6 / r.read_mbs;   /* seconds */
        total_write += (double)r.len / 1e6 / r.write_mbs; /* seconds */
    }
    printf("%-11s %7.2fM %10.1f %10.1f  (aggregate)\n", "TOTAL", total_bytes / 1e6,
           total_bytes / 1e6 / total_read, total_bytes / 1e6 / total_write);

    doc_free(&mixed); doc_free(&pretty); doc_free(&longstr);
    doc_free(&escapes); doc_free(&unicode); doc_free(&numbers);
    return 0;
}
