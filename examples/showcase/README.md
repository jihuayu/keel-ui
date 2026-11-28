# Showcase

`main.keel` is the functional showcase; `style.keel` owns structural spacing,
radius, and preview tokens for a separate visual-polish pass.

```sh
# Live preview server
KEELC_BIN=/path/to/keelc ./build/keel-ui dev examples/showcase

# Static SSR/Web bundle
./build/keel-ui build examples/showcase/main.keel --target=web \
  -o examples/showcase/dist

# Headless source and SSR checks
./build/keel-ui check examples/showcase/main.keel
```

The view demonstrates signal-backed labels and branches, composite flex
layout, an input, exported interactive callbacks, a Canvas, a WGSL shader
surface, and a `GpuView` host surface.
