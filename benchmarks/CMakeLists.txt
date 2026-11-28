add_executable(keel_ui_b9_bench bench_ui_b9.cpp)
target_link_libraries(keel_ui_b9_bench PRIVATE keel_dev Threads::Threads)
target_compile_features(keel_ui_b9_bench PRIVATE cxx_std_20)

if(BUILD_TESTING)
    add_test(NAME keel_ui_b9_bench_smoke COMMAND keel_ui_b9_bench --smoke --json)
    set_tests_properties(keel_ui_b9_bench_smoke PROPERTIES TIMEOUT 30)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME keel_ui_b9_python_smoke COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/bench_ui_b9.py"
        --bench "$<TARGET_FILE:keel_ui_b9_bench>" --smoke --no-check)
    set_tests_properties(keel_ui_b9_python_smoke PROPERTIES TIMEOUT 30)
endif()
