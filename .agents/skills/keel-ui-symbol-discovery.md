## APPLIES_WHEN

Adding a UI helper, resolving an undefined symbol, or bridging Keel code to a host.

## INVARIANTS & FORBIDDEN_ANTIPATTERNS

- Check `include/keel/ui/` for `keel::ui`, `include/keel/ui_host/` for `keel::ui_host`, and `include/keel/view_backend/` for `keel::view_backend`. The KView VM and GPUI embed entry points use C linkage.
- Trace a declaration to its definition, a caller or test, and its target in `CMakeLists.txt`. The Canvas C exports in `src/ui/canvas_ffi.cpp` are called from `x/ui/canvas.keel`. Find the existing declaration before adding a binding.
- Match units, lifetime and failure semantics before reusing a symbol. A forwarding wrapper needs a concrete conversion or ownership boundary. Keep the patch within the task's added and deleted LOC budget.

## CANONICAL_COMMANDS

From the repo root, set `b` to a configured single-config build directory.

```sh
rg -n '\b(keel_gpui_view_create|keel_canvas_create|keel_kview_execute|LayoutPipeline)\b' include src std x tests
rg -n 'add_library\((keel_ui_host_gpui|keel_kview_rt|keel_canvas) ' CMakeLists.txt
cmake --build "$b" --target keel_ui_host_gpui keel_kview_rt
nm -g "$b/libkeel_ui_host_gpui.a" "$b/libkeel_kview_rt.a" \
  | rg ' [TW] _?(keel_gpui_view_create|keel_kview_execute)$'
git diff --numstat HEAD
```

The archive query is for macOS/Linux. For Canvas, inspect the exports from the platform's `keel_canvas` shared library.

## EXIT_CHECKLIST

- Located the owning target, matched the declaration and verified the applicable symbol and caller.
- Reused the current contract or documented the boundary that needs a new API.
