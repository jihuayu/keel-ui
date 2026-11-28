const selector = 'canvas[data-keel-wgsl]'
const layers = new Map()
const pending = new Set()
let animation = 0, devicePromise

async function requestDevice() {
    const adapter = await navigator.gpu?.requestAdapter()
    return adapter ? adapter.requestDevice() : null
}

function shaderModule(source, hasUniforms) {
    return `
struct _keel_builtins { size: vec2f, time: f32, scale: f32 }
@group(0) @binding(0) var<uniform> keel: _keel_builtins;
${hasUniforms ? '@group(0) @binding(1) var<uniform> uniforms: Uniforms;' : ''}
${source}
struct _keel_vertex_output { @builtin(position) position: vec4f, @location(0) uv: vec2f }
@vertex fn _keel_vertex(@builtin(vertex_index) i: u32) -> _keel_vertex_output {
    let uv = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
    return _keel_vertex_output(vec4f(uv * vec2f(2.0, -2.0) + vec2f(-1.0, 1.0), 0.0, 1.0), uv);
}
@fragment fn _keel_fragment(vertex: _keel_vertex_output) -> @location(0) vec4f {
    let rgba = shade(vertex.uv);
    let alpha = clamp(rgba.a, 0.0, 1.0);
    return vec4f(rgba.rgb * alpha, alpha);
}
`
}

function unpackUniforms(text) {
    if (text.length > 8192 || text.length % 32 || /[^0-9a-f]/i.test(text))
        throw new Error('Invalid shader uniform buffer')
    const bytes = new Uint8Array(text.length / 2)
    for (let i = 0; i < bytes.length; ++i) bytes[i] = parseInt(text.slice(i * 2, i * 2 + 2), 16)
    return bytes
}

async function prepare(layer) {
    try {
        const device = await (devicePromise ??= requestDevice())
        if (!device || !layer.canvas.isConnected) return
        const uniformText = layer.uniforms
        const uniforms = unpackUniforms(uniformText)
        const format = navigator.gpu.getPreferredCanvasFormat()
        const module = device.createShaderModule({ code: shaderModule(layer.source, uniforms.length > 0) })
        const entries = [16, uniforms.length].filter(Boolean).map((minBindingSize, binding) => ({
            binding, visibility: GPUShaderStage.FRAGMENT, buffer: { type: 'uniform', minBindingSize },
        }))
        const layout = device.createBindGroupLayout({ entries })
        const pipeline = await device.createRenderPipelineAsync({
            layout: device.createPipelineLayout({ bindGroupLayouts: [layout] }),
            vertex: { module, entryPoint: '_keel_vertex' },
            fragment: { module, entryPoint: '_keel_fragment', targets: [{ format }] },
        })
        if (layers.get(layer.canvas) !== layer) return
        const context = layer.canvas.getContext('webgpu')
        if (!context) return
        context.configure({ device, format, alphaMode: 'premultiplied' })
        const buffers = entries.map(({ buffer }) => device.createBuffer({
            size: buffer.minBindingSize, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST,
        }))
        const bindings = device.createBindGroup({
            layout, entries: buffers.map((buffer, binding) => ({ binding, resource: { buffer } })),
        })
        layer.gpu = { device, context, pipeline, bindings, buffers }
        if (uniforms.length) device.queue.writeBuffer(buffers[1], 0, uniforms)
        layer.uploaded = uniformText
        wake(layer)
    } catch (error) {
        console.error('ShaderView pipeline could not be created', error)
    }
}

function cornerPath(width, height, radius) {
    if (!radius) return ''
    // Two cubic segments per corner, tangent to each other and to both edges.
    const middle = Math.pow(0.5, 0.25)
    const corners = [
        [width - radius, 0, 1, 0], [width, height - radius, 0, 1],
        [radius, height, -1, 0], [0, radius, 0, -1],
    ]
    return 'path("' + corners.map(([x, y, dx, dy], i) => {
        const point = (u, v) => `${x + radius * (dx * u - dy * v)} ${y + radius * (dy * u + dx * v)}`
        return `${i ? 'L' : 'M'}${point(0, 0)} C${point(0.45, 0)} ${point(2 * middle - 1, 0)} ` +
            `${point(middle, 1 - middle)} C${point(1, 2 * (1 - middle))} ${point(1, 0.55)} ${point(1, 1)}`
    }).join(' ') + ' Z")'
}

function wake(layer) {
    if (!layer?.visible || document.hidden) return
    pending.add(layer)
    if (!animation) animation = requestAnimationFrame(render)
}

function render(time) {
    animation = 0
    const work = Array.from(pending)
    pending.clear()
    for (const layer of work) {
        const { width, height, canvas } = layer
        if (!layer.visible || !width || !height || !canvas.isConnected || document.hidden ||
            canvas.checkVisibility?.({ opacityProperty: true, visibilityProperty: true }) === false) continue
        const radius = Math.min(width / 2, height / 2,
            parseFloat(getComputedStyle(canvas.parentElement).borderTopLeftRadius) || 0)
        if (radius !== layer.radius || width !== layer.clipWidth || height !== layer.clipHeight) {
            canvas.style.clipPath = cornerPath(width, height, radius)
            Object.assign(layer, { radius, clipWidth: width, clipHeight: height })
        }
        if (!layer.gpu) {
            layer.setup ??= prepare(layer)
            continue
        }
        const { device, context, pipeline, bindings, buffers } = layer.gpu
        const limit = device.limits.maxTextureDimension2D
        const scale = Math.min(window.devicePixelRatio || 1, limit / width, limit / height)
        if (layer.isStatic && layer.frameWidth === width && layer.frameHeight === height &&
            layer.scale === scale && layer.uploaded === layer.uniforms) continue
        if (layer.uploaded !== layer.uniforms) {
            const bytes = unpackUniforms(layer.uniforms)
            if (bytes.length !== buffers[1]?.size) continue
            device.queue.writeBuffer(buffers[1], 0, bytes)
            layer.uploaded = layer.uniforms
        }
        const pixelWidth = Math.max(1, Math.round(width * scale))
        const pixelHeight = Math.max(1, Math.round(height * scale))
        if (canvas.width !== pixelWidth) canvas.width = pixelWidth
        if (canvas.height !== pixelHeight) canvas.height = pixelHeight
        device.queue.writeBuffer(buffers[0], 0, new Float32Array([width, height, time / 1000, scale]))
        const encoder = device.createCommandEncoder()
        const pass = encoder.beginRenderPass({
            colorAttachments: [{
                view: context.getCurrentTexture().createView(), clearValue: [0, 0, 0, 0],
                loadOp: 'clear', storeOp: 'store',
            }],
        })
        pass.setPipeline(pipeline)
        pass.setBindGroup(0, bindings)
        pass.draw(3)
        pass.end()
        device.queue.submit([encoder.finish()])
        Object.assign(layer, { frameWidth: width, frameHeight: height, scale })
        if (!layer.isStatic) wake(layer)
    }
}

const intersection = new IntersectionObserver(entries => {
    for (const entry of entries) {
        const layer = layers.get(entry.target)
        if (!layer) continue
        layer.visible = entry.isIntersecting && entry.intersectionRect.width > 0 && entry.intersectionRect.height > 0
        if (layer.visible) wake(layer)
        else pending.delete(layer)
    }
})
const resize = new ResizeObserver(entries => {
    for (const entry of entries) {
        const layer = layers.get(entry.target)
        if (!layer) continue
        const { width, height } = entry.contentRect
        Object.assign(layer, { width, height })
        wake(layer)
    }
})

function mount(canvas) {
    if (layers.has(canvas)) return
    layers.set(canvas, {
        canvas, source: canvas.dataset.keelWgsl, uniforms: canvas.dataset.keelUniforms ?? '',
        isStatic: canvas.hasAttribute('data-keel-shader-static'), visible: false,
    })
    intersection.observe(canvas)
    resize.observe(canvas)
}

function unmount(canvas) {
    if (canvas.isConnected) return // Moving a native child preserves the retained frame.
    const layer = layers.get(canvas)
    if (!layer) return
    intersection.unobserve(canvas)
    resize.unobserve(canvas)
    pending.delete(layer)
    layers.delete(canvas)
    if (layer.gpu) {
        layer.gpu.context.unconfigure()
        for (const buffer of layer.gpu.buffers) buffer.destroy()
    }
}

function forCanvases(node, visit) {
    if (node.matches?.(selector)) visit(node)
    node.querySelectorAll?.(selector).forEach(visit)
}

if (navigator.gpu) {
    forCanvases(document, mount)
    new MutationObserver(records => {
        for (const record of records) {
            if (record.type === 'childList') {
                record.removedNodes.forEach(node => forCanvases(node, unmount))
                record.addedNodes.forEach(node => forCanvases(node, mount))
            } else if (record.attributeName === 'data-keel-uniforms') {
                const layer = layers.get(record.target)
                const uniforms = record.target.dataset.keelUniforms ?? ''
                if (layer && uniforms.length === layer.uniforms.length && !/[^0-9a-f]/i.test(uniforms)) {
                    layer.uniforms = uniforms
                    wake(layer)
                }
            } else if (!layers.has(record.target)) {
                forCanvases(record.target, canvas => wake(layers.get(canvas)))
            }
        }
    }).observe(document, {
        subtree: true, childList: true, attributes: true,
        attributeFilter: ['class', 'style', 'hidden', 'data-keel-uniforms'],
    })
    const wakeAll = () => layers.forEach(wake)
    document.addEventListener('visibilitychange', wakeAll)
    window.addEventListener('resize', wakeAll)
}
