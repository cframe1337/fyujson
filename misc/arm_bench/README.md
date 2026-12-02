# fyujson on-device ARM check & benchmark

The fyujson fork builds with **NEON** intrinsics on ARM (x86 uses SSE2/AVX2).
On x86, NEON development was only compile-verified through SIMDe; this
directory closes the gap by running the fork **on real ARM hardware**.

`fyujson_arm_bench.c` is a self-contained program that:

1. **SELFTEST** — checks correctness on the actual CPU:
   - round-trip doubles (boundary, subnormal, rounding-tie and 200k seeded
     random values): `bits(parse(write(d))) == bits(d)`
   - string escapes, raw UTF-8 (incl. 4-byte sequences), nested containers
     round-trip byte-identically
   - prints `SELFTEST: PASS 200017/200017 checks` on success
2. **BENCH** — parses/serializes six synthetic documents in memory (no input
   file needed), one per access pattern, so the SIMD paths can be judged
   individually instead of averaged into one number:

   | case | what it stresses |
   |---|---|
   | `mixed`      | numbers + short strings, minified (typical API payload) |
   | `whitespace` | the same data pretty-printed (whitespace skipping) |
   | `longstr`    | 200-byte ASCII strings (string scanning / bulk copy) |
   | `escapes`    | strings dense with `\"` `\\` `\n` `\t` `\u0001` (unescaping) |
   | `unicode`    | multi-byte UTF-8 strings (validation + copy) |
   | `numbers`    | arrays of doubles (number reader + FP writer) |

   Output is one `case <name>: <size> read=X write=Y MB/s` row each, then a
   `TOTAL` row. Write timings reuse one output buffer through a small arena
   allocator, so they measure the writer rather than `malloc`.

   Run the NEON build and the `_scalar` build back to back; the interesting
   number is the ratio per row, not the absolute MB/s.

## Option A — prebuilt binaries (no toolchain needed)

Static, self-contained (musl) binaries live in this directory next to the
source. Copy one matching the device to it and run, e.g.:

```shell
# from a PC with adb, device over USB with debugging enabled
adb push misc/arm_bench/fyujson_arm64_bench /data/local/tmp/fyujson_arm64_bench
adb shell 'chmod 755 /data/local/tmp/fyujson_arm64_bench && /data/local/tmp/fyujson_arm64_bench'
```

or copy the file to the phone and run it from Termux / a terminal app.

Binaries provided (all static, no libc dependency):

| binary | CPU target | purpose |
|---|---|---|
| `fyujson_arm64_bench` | arm64 (aarch64), NEON | normal run |
| `fyujson_arm64_bench_scalar` | arm64, scalar reference | comparison baseline |
| `fyujson_armv7_bench` | armv7 (cortex-a15 class), NEON | 32-bit devices |
| `fyujson_armv7_bench_scalar` | armv7, scalar reference | comparison baseline |

If a binary does not run on your device (kernel/CPU mismatch), use Option B.

## Option B — build on the device (Termux)

Files needed: `fyujson_arm_bench.c`, `../../src/yyjson.c`, `../../src/yyjson.h`
(i.e. this directory plus the fork's `src/`).

```shell
pkg install clang
cd misc/arm_bench
# NEON (default on aarch64):
clang -O3 -DNDEBUG -I../../src fyujson_arm_bench.c ../../src/yyjson.c -o fyujson_arm_bench -lm
./fyujson_arm_bench
# scalar reference (testing only, unsupported):
clang -O3 -DNDEBUG -I../../src -DYYJSON_DISABLE_SIMD=1 -DYYJSON_ENABLE_SCALAR_FALLBACK=1 \
      fyujson_arm_bench.c ../../src/yyjson.c -o fyujson_arm_bench_scalar -lm
./fyujson_arm_bench_scalar
```

On 32-bit ARM make sure NEON is enabled, e.g. `-mcpu=cortex-a15` (or
`-mfpu=neon -mfloat-abi=hard` as appropriate for your CPU).

## What to report back

Please run both builds (NEON and scalar) and send along:

- `build: ...`, `SELFTEST: ...`, `bench: ...` output lines (a FAIL line,
  if any, is a bug — please include it verbatim)
- device model / SoC and OS (e.g. Snapdragon 778G, Android 14, Termux)

SELFTEST must pass with 200017/200017 checks (the exact total depends on the
case list). On the NEON vs scalar comparison, what the fork measured on x86
(SSE2 vs scalar, interleaved medians) is a useful expectation:

| case | read | write |
|---|---|---|
| longstr | **1.8x** | 1.05x |
| whitespace | 1.03x | 1.01x |
| unicode | 0.98x | **1.11x** |
| escapes | 0.94x | **1.07x** |
| mixed / numbers | ~1.0x | ~1.0x |

i.e. the vector scanners pay off on *long* unbroken ASCII runs and on
escape/UTF-8 dense strings written out; short-segment workloads sit at
parity, and a single averaged number would hide that.

## Results from real hardware

Reported so far (aarch64 SELFTEST passes on both, 200017/200017):

| device | CPU | build | read | write |
|---|---|---|---|---|
| Vontar H618 (Armbian 6.17, trixie) | sun50i-h616 4x1.32 GHz | NEON | 53.9 | 90.5 |
| Vontar H618 | sun50i-h616 4x1.32 GHz | scalar | 54.7 | 91.2 |
| Samsung SM-A356E (Android 16) | Exynos 1380 4p+4e @2.4 GHz | NEON aarch64 | 441.8 | 750.4 |
| Samsung SM-A356E | Exynos 1380 | scalar aarch64 | 456.9 | 748.3 |
| Samsung SM-A356E | Exynos 1380 | NEON armv7 | 267.7 | 464.7 |
| Samsung SM-A356E | Exynos 1380 | scalar armv7 | 285.4 | 459.0 |

These are from the earlier single-document version of this bench, whose
payload is dominated by short strings and numbers - the regime where SIMD is
at parity by design. Use the per-case output to see the long-run cases.

Note: the four prebuilt binaries are committed to this branch (1.3 MB total,
static musl, stripped) so they can be copied straight to a phone without a
toolchain. They are reproducible from the source in this directory with the
commands above, or with a cross-compiler such as zig targets
`aarch64-linux-musl` / `arm-linux-musleabihf`:

```shell
ZIG=zig
$ZIG cc -target aarch64-linux-musl -O3 -DNDEBUG -static -s -I../../src \
    fyujson_arm_bench.c ../../src/yyjson.c -o fyujson_arm64_bench -lm
$ZIG cc -target aarch64-linux-musl -O3 -DNDEBUG -static -s -I../../src \
    -DYYJSON_DISABLE_SIMD=1 -DYYJSON_ENABLE_SCALAR_FALLBACK=1 \
    fyujson_arm_bench.c ../../src/yyjson.c -o fyujson_arm64_bench_scalar -lm
$ZIG cc -target arm-linux-musleabihf -mcpu=cortex_a15 -O3 -DNDEBUG -static -s \
    -I../../src fyujson_arm_bench.c ../../src/yyjson.c -o fyujson_armv7_bench -lm
$ZIG cc -target arm-linux-musleabihf -mcpu=cortex_a15 -O3 -DNDEBUG -static -s \
    -I../../src -DYYJSON_DISABLE_SIMD=1 -DYYJSON_ENABLE_SCALAR_FALLBACK=1 \
    fyujson_arm_bench.c ../../src/yyjson.c -o fyujson_armv7_bench_scalar -lm
```
