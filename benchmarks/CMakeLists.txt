add_executable(keel_ui_b9_bench bench_ui_b9.cpp)
target_link_libraries(keel_ui_b9_bench PRIVATE keel_dev keel_ui_lowerer Threads::Threads)
target_compile_features(keel_ui_b9_bench PRIVATE cxx_std_20)

add_executable(keel_ui_runtime_bench bench_ui_runtime.cpp)
target_link_libraries(keel_ui_runtime_bench PRIVATE keel_ui Threads::Threads)
target_compile_features(keel_ui_runtime_bench PRIVATE cxx_std_20)

if(BUILD_TESTING)
    add_test(NAME keel_ui_b9_bench_smoke COMMAND keel_ui_b9_bench --smoke --json)
    set_tests_properties(keel_ui_b9_bench_smoke PROPERTIES TIMEOUT 30)
    if(Python3_Interpreter_FOUND)
        add_test(NAME keel_ui_b9_python_smoke COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/bench_ui_b9.py"
            --bin "$<TARGET_FILE:keel_ui_b9_bench>" --smoke --no-check)
        set_tests_properties(keel_ui_b9_python_smoke PROPERTIES TIMEOUT 30)
    endif()
    add_test(NAME keel_ui_runtime_bench_smoke COMMAND keel_ui_runtime_bench --smoke --json)
    set_tests_properties(keel_ui_runtime_bench_smoke PROPERTIES TIMEOUT 60)
    if(KEEL_UI_KEELC)
        add_test(NAME keelc_ui_reactive_10k_bench COMMAND "${KEEL_UI_KEELC}" run
            "${CMAKE_CURRENT_SOURCE_DIR}/bench_ui_reactive_10k.keel")
        set_tests_properties(keelc_ui_reactive_10k_bench PROPERTIES
            TIMEOUT 60
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            ENVIRONMENT "KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
    endif()
endif()
