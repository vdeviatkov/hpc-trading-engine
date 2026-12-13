# Benchmarking methodology

How performance numbers in this repository are produced and reported. A
result that doesn't follow these rules shouldn't be published in the README
or in `docs/benchmarks/`.

## Rules

1. **Never invent or extrapolate numbers.** Every published figure comes
   from a run whose environment is recorded next to it.
2. **Linux on Zen 5 is the reference platform.** macOS/Apple Silicon numbers
   are a secondary comparison and are labelled as such.
3. **Identical inputs everywhere.** Workloads are generated from fixed seeds
   with `hte::uniform_int` (`include/hte/core/random.hpp`).
   `std::uniform_int_distribution` and friends are implementation-defined:
   libc++ and libstdc++ produce different streams from the same seed. The
   Phase 2 workload had this bug, and macOS and Linux ran different order
   flows.
4. **Report distributions, not just means:** p50, p90, p99, p99.9, p99.99 and
   max, together with the timer's resolution and overhead.
5. **State measurement boundaries.** In-process engine latency, OS networking
   latency and venue round trips are different quantities and are never mixed.
6. **Correctness first.** An optimized implementation is benchmarked only
   after it passes the differential tests against the reference.

## Reference machine

| | |
|---|---|
| CPU | AMD Ryzen 9 9950X (Zen 5), 16 cores / 32 threads, 2 CCDs, 1 MB L2 per core, 32 MB L3 per CCD |
| OS | Ubuntu 24.04.5, kernel 7.0.0 |
| Compiler | GCC 13.3.0 (`release` preset: `-O3 -DNDEBUG`, no `-march=native`) |
| Frequency | `performance` governor, boost **enabled** (not changeable without root; see below) |

## Running

```bash
cmake --preset release && cmake --build --preset release

# Pin to one physical core and keep its SMT sibling idle
# (on this machine CPU 2's sibling is CPU 18: see
#  /sys/devices/system/cpu/cpu2/topology/thread_siblings_list).
taskset -c 2 ./build/release/benchmarks/hte_benchmarks \
  --benchmark_filter='MixedFlow|AddCancel|RestThen' \
  --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
```

Hardware counters (cycles, instructions, branch misses, L1D read misses) are
collected **inside** the throughput benchmark with `perf_event_open`, around
the timed request loop only, so setup and workload generation are excluded
(`benchmarks/common/perf_counters.hpp`). This requires
`kernel.perf_event_paranoid <= 2`:

```bash
sudo sysctl kernel.perf_event_paranoid=1   # until reboot
```

If access is denied, the benchmarks still run and simply omit the counters.

Profiles:

```bash
cmake -S . -B build/profile -G Ninja -DCMAKE_BUILD_TYPE=Release \
  "-DCMAKE_CXX_FLAGS=-g -fno-omit-frame-pointer" -DHTE_BUILD_TESTS=OFF
cmake --build build/profile
taskset -c 2 perf record -F 4999 -g ./build/profile/benchmarks/hte_benchmarks \
  --benchmark_filter='MixedFlowThroughput<Pooled64K>' --benchmark_min_time=3s
perf report --no-children --sort symbol
```

## Per-request latency timer

`benchmarks/common/cycle_timer.hpp` times each request individually:

| Platform | Source | Observed resolution | Overhead (median, included in samples) |
|---|---|---|---|
| Zen 5 / Linux | `lfence; rdtsc; lfence` … `rdtscp; lfence` | **≈10.02 ns** (the TSC advances in steps of about 10 ns on this CPU) | 10–20 ns |
| Apple M4 / macOS | `steady_clock` | 41.67 ns (24 MHz counter) | < 1 tick |

Percentiles are therefore quantized to multiples of the resolution.
Differences smaller than one quantum are not meaningful. For averages, use
the throughput benchmarks (time per request = 1 / throughput), which aren't
affected by timer resolution.

## Known sources of noise

- **Turbo boost** is enabled on the reference machine. Run-to-run variation
  of the medians is ≤ 2% for the throughput benchmarks reported so far, but
  absolute numbers depend on thermal state. Disable it for tighter results:
  `echo 0 | sudo tee /sys/devices/system/cpu/cpufreq/boost`.
- **No isolated cores** (`isolcpus`/`nohz_full` aren't configured).
  Interrupts and kernel work land on the benchmark core, which explains the
  variable maximum latencies (single-digit to tens of µs). Tail percentiles
  up to p99.99 are stable across runs; max is not.
- **Caches are warm** in all benchmarks: each iteration builds a fresh engine
  but replays the same workload. Cold-cache behaviour is not measured yet.

## Benchmark harness pitfall

With GCC 13 and Google Benchmark 1.9.4, reading back a local `size_t` after
passing it to `benchmark::DoNotOptimize` returned a stack address on
Linux/x86 (Apple Clang was unaffected). Don't read values you have passed
to `DoNotOptimize`. Read the state you need from the object under test
instead.

## ThreadSanitizer on Linux

GCC 13's TSan runtime aborts with `FATAL: ThreadSanitizer: unexpected memory
mapping` on kernels with high ASLR entropy (`vm.mmap_rnd_bits` = 32).
Disable ASLR for the test process:

```bash
setarch $(uname -m) -R ./build/tsan/tests/hte_unit_tests
```

LLVM 18+ runtimes re-execute themselves without ASLR automatically (the CI
TSan job uses LLVM 20).

## Thread placement

For multi-threaded measurements, state the CPUs used and their relationship:
SMT sibling, same CCD or cross CCD. On the reference machine CPUs 0–7 and
16–23 share CCD0's L3, CPUs 8–15 and 24–31 share CCD1's, and CPU *n* and
*n*+16 are SMT siblings. Check with
`/sys/devices/system/cpu/cpuN/cache/index3/shared_cpu_list`.
