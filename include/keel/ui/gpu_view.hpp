#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>

namespace keel::ui {

struct GpuViewport {
    uint32_t pixel_width = 0;
    uint32_t pixel_height = 0;
    float scale = 1;
    friend bool operator==(const GpuViewport&, const GpuViewport&) = default;
};

// A platform adapter owns the native resource and any synchronization needed
// by its compositor. Publish only compositor-ready content. A resource must
// stay readable until the compositor releases it, including after a newer
// frame has replaced it in the mailbox.
class GpuSurface {
public:
    virtual ~GpuSurface() = default;
};

struct GpuFrame {
    GpuViewport viewport;
    uint64_t sequence;
    std::shared_ptr<const GpuSurface> surface;
};

class GpuRenderer {
public:
    virtual ~GpuRenderer() = default;
    virtual void resize(GpuViewport viewport) noexcept = 0;
    virtual std::shared_ptr<const GpuSurface> render(std::stop_token stop) noexcept = 0;
    virtual void shutdown() noexcept {}
};

// The presentation thread owns the host and calls resize, take_frame, and
// shutdown. request_frame can also run on the engine thread while the host is
// alive. Requests coalesce. Renderer callbacks run exclusively on the render
// thread and must never wait on either caller thread. Long renders should
// honor the stop token so teardown can join promptly.
class GpuViewHost {
public:
    explicit GpuViewHost(std::unique_ptr<GpuRenderer> renderer);
    ~GpuViewHost();
    GpuViewHost(const GpuViewHost&) = delete;
    GpuViewHost& operator=(const GpuViewHost&) = delete;

    void resize(GpuViewport viewport) noexcept;
    void request_frame() noexcept;
    [[nodiscard]] std::optional<GpuFrame> take_frame() noexcept;
    void shutdown() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace keel::ui
