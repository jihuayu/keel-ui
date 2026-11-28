# Showcase

`main.kova` defines the reactive controls and visual surfaces. `style.kova`
defines the card, control, and preview styles.

```sh
# Live preview server
KOVAR_BIN=/path/to/kovar ./build/kovar-ui dev examples/showcase

# Static SSR/Web bundle
./build/kovar-ui build examples/showcase/main.kova --target=web \
  -o examples/showcase/dist

# Headless source and SSR checks
./build/kovar-ui check examples/showcase/main.kova

# Exercise the mounted controls and print their rendered values
/path/to/kovar run examples/showcase/main.kova
```

The native command mounts a reactive graph and dispatches the controls against
it. The dev preview and web bundle render the initial state and expose event
bindings for a host. The three labeled surfaces demonstrate Canvas, a WGSL
shader, and `GpuView`.
