# Showcase

`main.keel` defines the reactive controls and visual surfaces. `style.keel`
defines the card, control, and preview styles.

```sh
# Live preview server
KEELC_BIN=/path/to/keelc ./build/keel-ui dev examples/showcase

# Static SSR/Web bundle
./build/keel-ui build examples/showcase/main.keel --target=web \
  -o examples/showcase/dist

# Headless source and SSR checks
./build/keel-ui check examples/showcase/main.keel

# Exercise the mounted controls and print their rendered values
/path/to/keelc run examples/showcase/main.keel
```

The native command mounts a reactive graph and dispatches the controls against
it. The dev preview and web bundle render the initial state and expose event
bindings for a host. The three labeled surfaces demonstrate Canvas, a WGSL
shader, and `GpuView`.
