cmake_minimum_required(VERSION 3.22)
project(kovar_android LANGUAGES CXX)

set(KOVAR_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "Kovar UI source tree")
set(KOVAR_ANDROID_ICU_ROOT "" CACHE PATH "Directory of ICU installations for each Android ABI")

add_library(kovar_android SHARED
    "${KOVAR_SOURCE_ROOT}/src/ui_host/android/android_host.cpp"
    "${KOVAR_SOURCE_ROOT}/src/ui_host/android/android_jni.cpp")
target_compile_features(kovar_android PUBLIC cxx_std_20)
target_compile_options(kovar_android PUBLIC -fexperimental-library)
target_link_options(kovar_android PRIVATE -fexperimental-library)
target_include_directories(kovar_android PUBLIC "${KOVAR_SOURCE_ROOT}/include")
target_link_libraries(kovar_android PRIVATE android)

# The semantic bridge uses the canonical native agent engine and ICU. An
# embedding engine can also link kovar_ui_host_android with its own ICU.
if(KOVAR_ANDROID_ICU_ROOT)
    set(ICU_ROOT "${KOVAR_ANDROID_ICU_ROOT}/${ANDROID_ABI}")
    list(PREPEND CMAKE_FIND_ROOT_PATH "${ICU_ROOT}")
    set(kovar_library_suffixes "${CMAKE_FIND_LIBRARY_SUFFIXES}")
    set(CMAKE_FIND_LIBRARY_SUFFIXES .a)
    find_package(ICU REQUIRED COMPONENTS i18n uc data)
    set(CMAKE_FIND_LIBRARY_SUFFIXES "${kovar_library_suffixes}")
    target_sources(kovar_android PRIVATE
        "${KOVAR_SOURCE_ROOT}/src/ui_host/android/android_agent.cpp"
        "${KOVAR_SOURCE_ROOT}/src/ui/agent_bridge.cpp"
        "${KOVAR_SOURCE_ROOT}/src/obs/agent_stream.cpp"
        "${KOVAR_SOURCE_ROOT}/src/view_backend/agent_schema.cpp"
        "${KOVAR_SOURCE_ROOT}/src/view_backend/view_hir.cpp"
        "${KOVAR_SOURCE_ROOT}/src/view_backend/kview_wire.cpp"
        "${KOVAR_SOURCE_ROOT}/src/view_backend/kview_verifier.cpp")
    target_link_libraries(kovar_android PRIVATE ICU::i18n ICU::uc ICU::data)
endif()
