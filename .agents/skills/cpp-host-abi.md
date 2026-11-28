## APPLIES_WHEN

Changing the native host adapter, mount records, KView VM or Canvas FFI.

## INVARIANTS & FORBIDDEN_ANTIPATTERNS

- `keel_ui_host_gpui` links `keel_ui`. Keep GPUI C declarations in `include/keel/ui_host/gpui_embed.hpp` and mount record layout checks in `include/keel/ui/mount_batch.hpp` aligned. Preserve ABI version checks, units, widths and offsets. GPUI callbacks borrow arguments for the call and must return normally.
- Use `keel_kview_rt` for `include/keel/runtime/rt_kview_vm.h`. The separate `keel_ui_runtime` provides the host runtime used by the compiler client and state migration. The KView archive is installed under `lib/<triple>/` for the selected target.
- Keep Canvas handle signatures aligned between `src/ui/canvas_ffi.cpp` and `x/ui/canvas.keel`. Pair canvas and request handles with their respective destroy calls. Keep exception translation inside the C++ implementation.

## CANONICAL_COMMANDS

Set `b` to a fresh build directory. This Clang sanitizer build exercises GPUI and KView without requiring an external compiler.

```sh
san='-fsanitize=address,undefined -fno-omit-frame-pointer'
CC=clang CXX=clang++ cmake -S . -B "$b" -DCMAKE_BUILD_TYPE=Debug \
  -DBUILD_TESTING=ON -DKEEL_UI_KEELC= -DCMAKE_C_FLAGS="$san" \
  -DCMAKE_CXX_FLAGS="$san" -DCMAKE_OBJCXX_FLAGS="$san" -DCMAKE_EXE_LINKER_FLAGS="$san"
cmake --build "$b" --config Debug --target keel_ui_host_gpui_tests keelc_rt_kview_vm_tests
ctest --test-dir "$b" -C Debug --output-on-failure --no-tests=error \
  -R '^(keel_ui_host_gpui_tests|keelc_rt_kview_vm_tests)$'
```

For compiler linkage, configure with `-DKEEL_UI_KEELC="$compiler"` pointing to a compatible Stage-1 executable, build `keel_kview_rt`, and select `^keelc_kview_runtime_link$` in CTest.

## EXIT_CHECKLIST

- Caller, export, wire layout and target agree. Checked ownership, failure cleanup and the supported host or target variants affected by the change.
