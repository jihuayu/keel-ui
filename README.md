# kovar-ui

Kovar UI packages, the ViewHIR and KView runtime, server-side rendering, the
preview daemon, the headless simulator, and native host adapters. Extracted
from compiler revision `21852bb5f1746ae09c84fc0cb3be3fb13442ac6c`.

## Build and test

Use CMake 3.20 or newer and a C11/C++20 toolchain. macOS also builds the
Objective-C++ host with the system Cocoa frameworks.

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/kovar-ui --help
```

The native build uses ICU, PangoCairo, and libwebp. Install the development
packages for PangoCairo and libwebp so pkg-config can find them. Set
`-DKOVAR_UI_ENABLE_GTK4=ON` to also link GTK 4. CTest includes the web
resume suite when Node.js is available.

Native builds link a KView runtime archive for the requested target. The
installed CLI looks for `lib/<target>/libkovar_kview_rt.a` under its installation
prefix. To add a cross-target runtime, configure CMake with the matching
toolchain, build the `kovar_kview_rt` target, and install the `KViewRuntime`
component into the same prefix. Set `-DKOVAR_UI_RUNTIME_TARGET=<triple>` when the
toolchain needs an explicit archive target label.

## Test with the Kovar compiler

Use the Kovar 0.3.0 Stage-1 toolchain, including its standard library and
runtime archives. CMake takes the compiler path
from `-DKOVAR_UI_KOVAR_BIN=/path/to/kovar`, `KOVAR_BIN`, or `PATH`, in that order.
An empty `-DKOVAR_UI_KOVAR_BIN=` disables the compiler-driven tests. Those tests
also require Python 3.

```sh
KOVAR_BIN=/path/to/kovar ./scripts/test.sh
```

The script builds in a temporary directory, runs CTest, and checks the CLI.
At runtime, `KOVAR_BIN` overrides the compiler used by `kovar-ui`.

Kovar programs can import `x.ui.canvas` and link the native `kovar_canvas`
library. For example, run the Canvas 2D fixture on macOS with:

```sh
kovar run tests/fixtures/ui_canvas.kova \
  --link-lib="$PWD/build/libkovar_canvas.dylib" \
  --link-lib="-Wl,-rpath,$PWD/build"
```

On Linux, use `libkovar_canvas.so` and `--link-lib="--rpath=$PWD/build"`.

## Workbench frame budgets

The workbench engines are available through the `kovar_ui_workbench` CMake
target and `kovar/ui/workbench.hpp`. Kovar view builders live in
`x.ui.workbench` subpackages. Their table, editor and diff lists start with
at most 64 rows. Controllers can set `first_row` and `row_count` (or
`first_line` and `line_count` for the editor) from the viewport and logical
scroll position to keep the mounted row source bounded.

```sh
./build/kovar-ui sim --trace --workbench data-table
./build/kovar-ui sim --trace --workbench diff-view
```

These simulator scenarios report peak wall-clock frame time in `frame_ms`.
They include viewport updates and layout/mount commits for a 120,000-row
table and both modes of a diff over 120,000 source lines. Each command exits
with status 1 if any measured frame exceeds 8.33 ms.

## Conformance verification

`kovar-ui verify` cross-checks the Settings view, agent sidecar, snapshot,
trajectory and platform-parity fixtures as one policy-bound suite. It can also
record and validate `kovar.ui.evidence.v1` results produced by an executed test:

```sh
./build/kovar-ui verify --format=json
./build/tests/kovar_ui_sim_pipeline_tests \
  --case-results build/.kovar-cache/sim-case-results.json
./build/kovar-ui verify \
  --evidence build/.kovar-cache/ui-evidence.jsonl \
  --case-results sim=build/.kovar-cache/sim-case-results.json \
  --record-host sim \
  --host-binary sim=build/tests/kovar_ui_sim_pipeline_tests \
  --format=json
./build/kovar-ui verify \
  --evidence build/.kovar-cache/ui-evidence.jsonl \
  --host-binary sim=build/tests/kovar_ui_sim_pipeline_tests \
  --require-hosts sim --format=json
```

Recording accepts only complete, digest-current result files emitted by the
test that executed the cases. Evidence includes the observed approval outcome
and trace measurements, is bound to the exact host executable and Settings
input digests, and is upserted by host and case. A recording-only call reports
partial coverage and preserves other rows. Run the publication check with
`--require-hosts` as a separate command; it validates all required coverage
before considering a store publishable. A publication check with
`--require-hosts sim,web,macos,windows` fails when a host's build credentials
or case records are absent.

Installed builds load Settings fixtures from
`share/kovar-ui/conformance/fixtures`. The default evidence store is
`$KOVAR_CACHE_DIR/ui-evidence.jsonl` when set, otherwise a per-user state
directory. `KOVAR_UI_FIXTURES` and `KOVAR_UI_EVIDENCE` override both defaults.

## Visual evidence

`kovar-ui evidence` compares rendered P6 PPM artifacts with CIEDE2000
perceptual statistics. Repeated inputs form a rectangular reference/candidate
matrix, and each cell reports mean, P95, and maximum pixel ΔE00:

```sh
./build/kovar-ui evidence \
  --reference native=render/native.ppm \
  --candidate simulated=render/sim.ppm \
  --candidate web=render/web.ppm \
  --threshold=2 --format=json
```

Directories expand to their sorted `*.ppm` files. The command exits nonzero
when any cell's maximum ΔE00 exceeds the threshold.

## Benchmarks

The bundled harnesses exercise the production SSR emitter, Fast Refresh
daemon, simulator, shader compositor, and GpuView render thread:

```sh
python3 benchmarks/bench_ui_b9.py --ssr-budget-us 50 --refresh-budget-ms 10
./build/benchmarks/kovar_ui_runtime_bench --json
KOVAR_BIN=/path/to/kovar /path/to/kovar run benchmarks/bench_ui_reactive_10k.kova
```

`kovar_ui_runtime_bench` reports 10,000-label reactive text/paint fan-out,
layout/diff operations, and Canvas, shader-submission, and `GpuViewHost`
frame throughput with P50/P95/max frame times. The Kovar harness reports
10,000-row direct signal fan-out and sparse selector switching. CTest runs
short smoke variants of all three.
