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
2. **BENCH** — parses/serializes a synthetic ~1.24 MB document in memory
   (no input file needed) and prints e.g.
   `bench: read=812.3 MB/s write=902.1 MB/s (best of 5)`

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

Reference numbers on an x86-64 server class machine (SSE2) are roughly
`read=1500+ MB/s write=1400+ MB/s`; mobile CPUs are expectedly slower, but
the NEON build should be measurably faster than the scalar build on
string-heavy JSON, and SELFTEST must pass with 200017/200017 checks.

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
