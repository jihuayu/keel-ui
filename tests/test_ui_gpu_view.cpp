#include "keel/ui/gpu_view.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <semaphore>
#include <thread>

using namespace keel::ui;
using namespace std::chrono_literals;

namespace {

void check(bool result, const char* message) {
    if (!result) {
        std::cerr << message << '\n';
        std::abort();
    }
}

struct Surface final : GpuSurface {};

struct RenderProbe {
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};
    std::thread::id thread;
    std::thread::id shutdown_thread;
    std::atomic<unsigned> renders{0};
    std::atomic<bool> block_for_stop{false};
    bool stopped = false;
    bool destroyed = false;
};

class Renderer final : public GpuRenderer {
public:
    explicit Renderer(RenderProbe& probe) : probe_(probe) {}
    ~Renderer() override { probe_.destroyed = true; }

    void resize(GpuViewport viewport) noexcept override { viewport_ = viewport; }

    std::shared_ptr<const GpuSurface> render(std::stop_token stop) noexcept override {
        const auto count = ++probe_.renders;
        probe_.thread = std::this_thread::get_id();
        if (count == 1 || probe_.block_for_stop) {
            probe_.entered.release();
            if (count == 1) {
                probe_.resume.acquire();
            } else {
                std::binary_semaphore canceled{0};
                std::stop_callback callback(stop, [&] { canceled.release(); });
                canceled.acquire();
                probe_.stopped = stop.stop_requested();
            }
        }
        check(viewport_.pixel_width > 0 && viewport_.pixel_height > 0, "rendered an empty viewport");
        return std::make_shared<Surface>();
    }

    void shutdown() noexcept override { probe_.shutdown_thread = std::this_thread::get_id(); }

private:
    RenderProbe& probe_;
    GpuViewport viewport_;
};

GpuFrame next_frame(GpuViewHost& host) {
    const auto deadline = std::chrono::steady_clock::now() + 4s;
    do {
        if (auto frame = host.take_frame()) return std::move(*frame);
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    check(false, "frame was not published");
    std::abort();
}

void test_render_thread() {
    RenderProbe probe;
    GpuViewHost host(std::make_unique<Renderer>(probe));
    host.resize({200, 100, 1});
    check(probe.entered.try_acquire_for(4s), "render thread did not start");
    const auto render_thread = probe.thread;
    check(render_thread != std::this_thread::get_id(), "render ran on the UI thread");
    check(!host.take_frame(), "unfinished frame escaped");
    const GpuViewport resized{500, 300, 2};
    host.resize(resized);
    std::thread engine([&] {
        check(render_thread != std::this_thread::get_id(), "render ran on the engine thread");
        for (int i = 0; i < 1000; ++i) host.request_frame();
    });
    engine.join();
    probe.resume.release();
    const auto frame = next_frame(host);
    check(frame.viewport == resized && frame.sequence == 2, "resize did not discard the stale frame");
    host.request_frame();
    check(next_frame(host).sequence == 3, "new frame was not submitted");
    check(!host.take_frame(), "frame was delivered twice");

    probe.block_for_stop = true;
    host.request_frame();
    check(probe.entered.try_acquire_for(4s), "cancelable render did not start");
    host.shutdown();
    host.shutdown();
    check(probe.stopped && probe.destroyed && probe.shutdown_thread == render_thread,
          "renderer did not stop and release on its own thread");
    check(!host.take_frame() && frame.surface, "shutdown did not preserve the presented frame");
}

} // namespace

int main() {
    test_render_thread();
}
