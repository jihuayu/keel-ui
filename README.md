# keel-ui

Keel UI packages, the ViewHIR and KView runtime, server-side rendering, the
preview daemon, the headless simulator, and native host adapters. Extracted
from Keel revision `21852bb5f1746ae09c84fc0cb3be3fb13442ac6c`.

## Build and test

Use CMake 3.20 or newer and a C11/C++20 toolchain. macOS also builds the
Objective-C++ host with the system Cocoa frameworks.

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/keel-ui --help
```

The native build uses the sources in this checkout. Set
`-DKEEL_ENABLE_GTK4_NATIVE=ON` to link GTK 4 and Pango via pkg-config.
CTest includes the web resume suite when Node.js is available.

Native builds link a KView runtime archive for the requested target. The
installed CLI looks for `lib/<target>/libkeel_kview_rt.a` under its installation
prefix. To add a cross-target runtime, configure CMake with the matching
toolchain, build the `keel_kview_rt` target, and install the `KViewRuntime`
component into the same prefix. Set `-DKEEL_UI_RUNTIME_TARGET=<triple>` when the
toolchain needs an explicit archive target label.

## Test with the Keel compiler

Use a Stage-1 toolchain compatible with the pinned Keel revision, including
its standard library and runtime archives. CMake takes the compiler path
from `-DKEEL_UI_KEELC=/path/to/keelc`, `KEELC`, or `PATH`, in that order.
An empty `-DKEEL_UI_KEELC=` disables the compiler-driven tests. Those tests
also require Python 3.

```sh
KEELC=/path/to/keelc ./scripts/test.sh
```

The script builds in a temporary directory, runs CTest, and checks the CLI.
At runtime, `KEELC_BIN` overrides the compiler used by `keel-ui`.

## Conformance verification

`keel-ui verify` cross-checks the Settings view, agent sidecar, snapshot,
trajectory and platform-parity fixtures as one policy-bound suite. It can also
generate and validate `keel.ui.evidence.v1` records:

```sh
./build/keel-ui verify --format=json
./build/keel-ui verify \
  --evidence build/.keel-cache/ui-evidence.jsonl \
  --record-host sim --require-hosts sim --format=json
```

Evidence is bound to the exact host executable and Settings input digests.
Changing a view policy, sidecar digest, or host build makes the old sidecar,
approval coverage, and evidence stale until regenerated. A publication check
with `--require-hosts sim,web,macos,windows` also fails when a host's build
credentials or case records are absent.
