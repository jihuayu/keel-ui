cmake_minimum_required(VERSION 3.22)
project(keel_android LANGUAGES CXX)

set(KEEL_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "Keel UI source tree")
set(KEEL_ANDROID_ICU_ROOT "" CACHE PATH "Directory of ICU installations for each Android ABI")

add_library(keel_android SHARED
    "${KEEL_SOURCE_ROOT}/src/ui_host/android/android_host.cpp"
    "${KEEL_SOURCE_ROOT}/src/ui_host/android/android_jni.cpp")
target_compile_features(keel_android PUBLIC cxx_std_20)
target_compile_options(keel_android PUBLIC -fexperimental-library)
target_link_options(keel_android PRIVATE -fexperimental-library)
target_include_directories(keel_android PUBLIC "${KEEL_SOURCE_ROOT}/include")
target_link_libraries(keel_android PRIVATE android)

# The semantic bridge uses the canonical native agent engine and ICU. An
# embedding engine can also link keel_ui_host_android with its own ICU.
if(KEEL_ANDROID_ICU_ROOT)
    set(ICU_ROOT "${KEEL_ANDROID_ICU_ROOT}/${ANDROID_ABI}")
    list(PREPEND CMAKE_FIND_ROOT_PATH "${ICU_ROOT}")
    set(keel_library_suffixes "${CMAKE_FIND_LIBRARY_SUFFIXES}")
    set(CMAKE_FIND_LIBRARY_SUFFIXES .a)
    find_package(ICU REQUIRED COMPONENTS i18n uc data)
    set(CMAKE_FIND_LIBRARY_SUFFIXES "${keel_library_suffixes}")
    target_sources(keel_android PRIVATE
        "${KEEL_SOURCE_ROOT}/src/ui_host/android/android_agent.cpp"
        "${KEEL_SOURCE_ROOT}/src/ui/agent_bridge.cpp"
        "${KEEL_SOURCE_ROOT}/src/obs/agent_stream.cpp"
        "${KEEL_SOURCE_ROOT}/src/view_backend/agent_schema.cpp"
        "${KEEL_SOURCE_ROOT}/src/view_backend/view_hir.cpp"
        "${KEEL_SOURCE_ROOT}/src/view_backend/kview_wire.cpp"
        "${KEEL_SOURCE_ROOT}/src/view_backend/kview_verifier.cpp")
    target_link_libraries(keel_android PRIVATE ICU::i18n ICU::uc ICU::data)
endif()
