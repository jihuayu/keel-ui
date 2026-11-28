#include "keel/ui/gpu_view.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <semaphore>
#include <thread>

extern "C" int64_t keel_ui_hatch_acquire(int64_t key, uint32_t kind) noexcept;
extern "C" uint64_t keel_ui_hatch_resolve(int64_t lease, uint32_t kind) noexcept;
extern "C" void keel_ui_hatch_release(int64_t lease) noexcept;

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

void test_hatch() {
    static_assert(!std::is_convertible_v<Hatch<AppKitView>, Hatch<Win32View>>);
    static_assert(!std::is_convertible_v<HatchView<AppKitView>, HatchView<Win32View>>);
    int native = 0;
    const auto raw = reinterpret_cast<uintptr_t>(&native);
    HatchRegistry registry;
    const auto key = registry.publish<AppKitView>(raw);
    HatchRegistry other_registry;
    check(!other_registry.revoke(key), "foreign registry revoked a view");

    std::optional<HatchView<AppKitView>> escaped;
    check(HatchRegistry::with_view(key, [&](HatchView<AppKitView> view) {
        check(view.raw() == raw, "live hatch resolved incorrectly");
        escaped = view;
        std::thread other([&] {
            check(!view.raw() && !HatchRegistry::with_view(key, [](auto) {}),
                  "hatch crossed UI thread affinity");
        });
        other.join();
    }), "live hatch failed to acquire");
    check(escaped->raw() == 0, "hatch lease survived its scope");

    const auto appkit = static_cast<uint32_t>(NativeViewKind::AppKit);
    const auto win32 = static_cast<uint32_t>(NativeViewKind::Win32);
    check(!keel_ui_hatch_acquire(key.key(), win32), "wrong native kind was accepted at the ABI");
    const auto lease = keel_ui_hatch_acquire(key.key(), appkit);
    check(lease && keel_ui_hatch_resolve(lease, appkit) == raw &&
              !keel_ui_hatch_resolve(lease, win32), "ABI lease did not check its kind");
    check(registry.revoke(key) && !keel_ui_hatch_resolve(lease, appkit),
          "unmount left an active lease valid");
    keel_ui_hatch_release(lease);
    const auto replacement = registry.publish<AppKitView>(raw);
    check(replacement.key() != key.key() && !HatchRegistry::with_view(key, [](auto) {}),
          "stale hatch resolved a replacement view");

    Hatch<Gtk4View> destroyed;
    {
        HatchRegistry temporary;
        destroyed = temporary.publish<Gtk4View>(raw);
    }
    check(!HatchRegistry::with_view(destroyed, [](auto) {}), "destroyed registry left a live key");
}

} // namespace

int main() {
    test_render_thread();
    test_hatch();
}
