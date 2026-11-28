#pragma once

#include "kovar/ui_host/android_host.hpp"

#include <jni.h>

namespace kovar::ui_host {

// Create on a thread with access to the application's Java class loader.
// The returned host retains the KovarView and can submit from an engine thread.
[[nodiscard]] std::unique_ptr<AndroidNativeHost> attach_android_view(JNIEnv* env, jobject kovar_view);

// Called on the UI thread. Returns a JNI local reference to the mounted
// android.view.View (or null for a missing node).
[[nodiscard]] jobject android_hatch(JNIEnv* env, jobject kovar_view, ui::NodeId id);

} // namespace kovar::ui_host
