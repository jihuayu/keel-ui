#include "keel/ui_host/android_jni.hpp"

#include <android/hardware_buffer_jni.h>
#include <android/native_window_jni.h>
#include <android/surface_control.h>
#include <unistd.h>

#include <algorithm>
#include <exception>

namespace keel::ui_host {
namespace {

class Env {
public:
    explicit Env(JavaVM* vm) : vm_(vm) {
        const auto result = vm_->GetEnv(reinterpret_cast<void**>(&env_), JNI_VERSION_1_6);
        if (result == JNI_EDETACHED) {
            if (vm_->AttachCurrentThread(&env_, nullptr) != JNI_OK)
                throw std::runtime_error("cannot attach Android engine thread");
            attached_ = true;
        } else if (result != JNI_OK) {
            throw std::runtime_error("cannot get Android JNI environment");
        }
    }
    ~Env() { if (attached_) vm_->DetachCurrentThread(); }

    JNIEnv* operator->() const { return env_; }
    operator JNIEnv*() const { return env_; }

private:
    JavaVM* vm_;
    JNIEnv* env_ = nullptr;
    bool attached_ = false;
};

template<class T> class LocalRef {
public:
    LocalRef(JNIEnv* env, T value) : env_(env), value_(value) {}
    ~LocalRef() { if (value_) env_->DeleteLocalRef(value_); }
    LocalRef(const LocalRef&) = delete;
    LocalRef& operator=(const LocalRef&) = delete;

    operator T() const { return value_; }

private:
    JNIEnv* env_;
    T value_;
};

void checked(JNIEnv* env) {
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        throw std::runtime_error("Android View rejected a JNI request");
    }
}

template<class T>
T required(JNIEnv* env, T object) {
    checked(env);
    if (!object) throw std::runtime_error("cannot resolve Android JNI binding");
    return object;
}

jbyteArray utf8(JNIEnv* env, std::string_view text) {
    if (text.size() > std::numeric_limits<jsize>::max())
        throw std::length_error("Android JNI string too large");
    const auto length = static_cast<jsize>(text.size());
    const auto bytes = required(env, env->NewByteArray(length));
    if (length) env->SetByteArrayRegion(bytes, 0, length, reinterpret_cast<const jbyte*>(text.data()));
    return bytes;
}

struct Binding {
    JavaVM* vm = nullptr;
    jobject view = nullptr;
    jclass measurer = nullptr;
    jmethodID submit = nullptr, measure = nullptr, editing = nullptr, marked = nullptr, confirm = nullptr;
    jmethodID await = nullptr, cancel = nullptr, run_on_ui = nullptr;

    ~Binding() {
        if (!vm) return;
        try {
            Env env(vm);
            if (view) env->DeleteGlobalRef(view);
            if (measurer) env->DeleteGlobalRef(measurer);
        } catch (...) {
            // The JVM may already have shut down.
        }
    }
};

jmethodID method(JNIEnv* env, jclass type, const char* name, const char* signature) {
    return required(env, env->GetMethodID(type, name, signature));
}

void submit(JNIEnv* env, jobject view, jmethodID method, std::span<const std::byte> bytes) {
    const LocalRef buffer(env, required(env, env->NewDirectByteBuffer(
        const_cast<std::byte*>(bytes.data()), bytes.size())));
    env->CallVoidMethod(view, method, static_cast<jobject>(buffer));
    checked(env);
}

struct UiCallback {
    const std::function<void()>* dispatch = nullptr;
    std::exception_ptr failure;
};

} // namespace

std::unique_ptr<AndroidNativeHost> attach_android_view(JNIEnv* env, jobject view) {
    if (!view) throw std::invalid_argument("missing KeelView");
    auto binding = std::make_shared<Binding>();
    if (env->GetJavaVM(&binding->vm) != JNI_OK) throw std::runtime_error("cannot get Android JVM");
    binding->view = required(env, env->NewGlobalRef(view));
    const LocalRef view_type(env, required(env, env->GetObjectClass(view)));
    const LocalRef measure_type(env, required(env, env->FindClass("org/keel/ui/KeelTextMeasure")));
    const LocalRef confirmation_type(env, required(env, env->FindClass("org/keel/ui/KeelConfirmation")));
    binding->measurer = static_cast<jclass>(required(env, env->NewGlobalRef(measure_type)));
    binding->submit = method(env, view_type, "submitKeelFrame", "(Ljava/nio/ByteBuffer;)V");
    binding->measure = required(env, env->GetStaticMethodID(measure_type, "measure", "([BIFF)[F"));
    binding->editing = method(env, view_type, "isHumanEditing", "()Z");
    binding->marked = method(env, view_type, "hasMarkedText", "()Z");
    binding->confirm = method(env, view_type, "beginConfirmation", "([B)Lorg/keel/ui/KeelConfirmation;");
    binding->await = method(env, confirmation_type, "await", "(J)I");
    binding->cancel = method(env, confirmation_type, "cancel", "()V");
    binding->run_on_ui = method(env, view_type, "runOnUiThreadAndWait", "(J)V");

    return std::make_unique<AndroidNativeHost>(AndroidHostPlatform{
        .submit = [binding](auto bytes) {
            Env env(binding->vm);
            submit(env, binding->view, binding->submit, bytes);
        },
        .measure = [binding](std::string_view text, uint32_t font, float size, float width) {
            Env env(binding->vm);
            const LocalRef value(env, utf8(env, text));
            const LocalRef metrics(env, static_cast<jfloatArray>(required(env,
                env->CallStaticObjectMethod(binding->measurer, binding->measure,
                                            static_cast<jbyteArray>(value), jint(font), size, width))));
            jfloat shape[3];
            env->GetFloatArrayRegion(metrics, 0, 3, shape);
            checked(env);
            return ui::ShapedText{shape[0], shape[1], static_cast<size_t>(shape[2])};
        },
        .human_editing = [binding] {
            Env env(binding->vm);
            const auto value = env->CallBooleanMethod(binding->view, binding->editing);
            checked(env);
            return value == JNI_TRUE;
        },
        .has_marked_text = [binding] {
            Env env(binding->vm);
            const auto value = env->CallBooleanMethod(binding->view, binding->marked);
            checked(env);
            return value == JNI_TRUE;
        },
        .confirm = [binding](auto prompt, auto deadline, std::stop_token cancel) {
            using namespace std::chrono;
            if (cancel.stop_requested()) return ui::AgentDecision::Cancel;
            if (deadline <= steady_clock::now()) return ui::AgentDecision::Deny;
            Env env(binding->vm);
            const LocalRef message(env, utf8(env, prompt));
            const LocalRef ticket(env, required(env, env->CallObjectMethod(
                binding->view, binding->confirm, static_cast<jbyteArray>(message))));
            while (!cancel.stop_requested()) {
                const auto remaining = ceil<milliseconds>(deadline - steady_clock::now());
                if (remaining <= milliseconds::zero()) break;
                const auto result = env->CallIntMethod(static_cast<jobject>(ticket), binding->await,
                    static_cast<jlong>(std::min(remaining, milliseconds(25)).count()));
                checked(env);
                if (result != -1) return result == 1 ? ui::AgentDecision::Allow : ui::AgentDecision::Deny;
            }
            env->CallVoidMethod(ticket, binding->cancel);
            checked(env);
            return cancel.stop_requested() ? ui::AgentDecision::Cancel : ui::AgentDecision::Deny;
        },
        .run_on_ui = [binding](const std::function<void()>& dispatch) {
            UiCallback callback{&dispatch};
            Env env(binding->vm);
            env->CallVoidMethod(binding->view, binding->run_on_ui,
                                static_cast<jlong>(reinterpret_cast<intptr_t>(&callback)));
            checked(env);
            if (callback.failure) std::rethrow_exception(callback.failure);
        },
    });
}

jobject android_hatch(JNIEnv* env, jobject view, ui::NodeId id) {
    if (!view) return nullptr;
    const LocalRef type(env, required(env, env->GetObjectClass(view)));
    const auto hatch = method(env, type, "nativeViewOf", "(I)Landroid/view/View;");
    const auto result = env->CallObjectMethod(view, hatch, jint(id));
    checked(env);
    return result;
}

} // namespace keel::ui_host

extern "C" JNIEXPORT void JNICALL Java_org_keel_ui_KeelView_nativeRunDispatch(
    JNIEnv*, jobject, jlong callback) {
    auto* ui = reinterpret_cast<keel::ui_host::UiCallback*>(callback);
    if (!ui || !ui->dispatch) return;
    try {
        (*ui->dispatch)();
    } catch (...) {
        ui->failure = std::current_exception();
    }
}

extern "C" JNIEXPORT void JNICALL Java_org_keel_ui_KeelView_nativeMountBatch(
    JNIEnv* env, jobject view, jobject batch) {
    try {
        const auto* data = static_cast<const std::byte*>(env->GetDirectBufferAddress(batch));
        const auto size = env->GetDirectBufferCapacity(batch);
        if (!data || size < 0) throw std::invalid_argument("MountBatch requires a direct ByteBuffer");

        const keel::ui_host::LocalRef type(env, keel::ui_host::required(env, env->GetObjectClass(view)));
        const auto submit = keel::ui_host::method(env, type, "submitKeelFrame", "(Ljava/nio/ByteBuffer;)V");
        keel::ui_host::AndroidNativeHost host({
            .submit = [&](auto bytes) { keel::ui_host::submit(env, view, submit, bytes); },
            .measure = [](auto, auto, auto, auto) { return keel::ui::ShapedText{}; },
        });
        host.apply(keel::ui::MountBatch({data, static_cast<size_t>(size)}));
    } catch (const std::exception& error) {
        if (auto type = env->FindClass("java/lang/IllegalArgumentException"))
            env->ThrowNew(type, error.what());
    }
}

extern "C" JNIEXPORT jlong JNICALL Java_org_keel_ui_KeelGpuView_nativeCreateControl(
    JNIEnv* env, jobject, jobject surface) {
    if (__builtin_available(android 29, *)) {
        auto* window = ANativeWindow_fromSurface(env, surface);
        if (!window) return 0;
        auto* control = ASurfaceControl_createFromWindow(window, "Keel GpuView");
        ANativeWindow_release(window);
        return reinterpret_cast<jlong>(control);
    }
    return 0;
}

extern "C" JNIEXPORT void JNICALL Java_org_keel_ui_KeelGpuView_nativeDestroyControl(
    JNIEnv*, jobject, jlong handle) {
    if (__builtin_available(android 29, *)) {
        auto* control = reinterpret_cast<ASurfaceControl*>(handle);
        auto* transaction = ASurfaceTransaction_create();
        ASurfaceTransaction_reparent(transaction, control, nullptr);
        ASurfaceTransaction_apply(transaction);
        ASurfaceTransaction_delete(transaction);
        ASurfaceControl_release(control);
    }
}

extern "C" JNIEXPORT jboolean JNICALL Java_org_keel_ui_KeelGpuView_nativePresent(
    JNIEnv* env, jobject, jlong handle, jobject buffer, jint fence, jint width, jint height) {
    if (__builtin_available(android 29, *)) {
        auto* control = reinterpret_cast<ASurfaceControl*>(handle);
        auto* hardware = AHardwareBuffer_fromHardwareBuffer(env, buffer);
        if (!hardware) return JNI_FALSE;
        AHardwareBuffer_Desc description{};
        AHardwareBuffer_describe(hardware, &description);
        if (description.width == 0 || description.height == 0 ||
            description.width > INT32_MAX || description.height > INT32_MAX ||
            (description.usage & AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE) == 0)
            return JNI_FALSE;
        const int owned_fence = fence < 0 ? -1 : dup(fence);
        if (fence >= 0 && owned_fence < 0) return JNI_FALSE;
        auto* transaction = ASurfaceTransaction_create();
        ASurfaceTransaction_setGeometry(transaction, control,
            ARect{0, 0, int32_t(description.width), int32_t(description.height)},
            ARect{0, 0, width, height}, 0);
        ASurfaceTransaction_setBuffer(transaction, control, hardware, owned_fence);
        ASurfaceTransaction_setVisibility(transaction, control, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
        ASurfaceTransaction_apply(transaction);
        ASurfaceTransaction_delete(transaction);
        return JNI_TRUE;
    }
    return JNI_FALSE;
}
