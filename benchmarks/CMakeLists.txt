add_executable(kovar_ui_b9_bench bench_ui_b9.cpp)
target_link_libraries(kovar_ui_b9_bench PRIVATE kovar_dev kovar_ui_lowerer Threads::Threads)
target_compile_features(kovar_ui_b9_bench PRIVATE cxx_std_20)

add_executable(kovar_ui_runtime_bench bench_ui_runtime.cpp)
target_link_libraries(kovar_ui_runtime_bench PRIVATE kovar_ui Threads::Threads)
target_compile_features(kovar_ui_runtime_bench PRIVATE cxx_std_20)

if(BUILD_TESTING)
    add_test(NAME kovar_ui_b9_bench_smoke COMMAND kovar_ui_b9_bench --smoke --json)
    set_tests_properties(kovar_ui_b9_bench_smoke PROPERTIES TIMEOUT 30)
    if(Python3_Interpreter_FOUND)
        add_test(NAME kovar_ui_b9_python_smoke COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/bench_ui_b9.py"
            --bin "$<TARGET_FILE:kovar_ui_b9_bench>" --smoke --no-check)
        set_tests_properties(kovar_ui_b9_python_smoke PROPERTIES TIMEOUT 30)
    endif()
    add_test(NAME kovar_ui_runtime_bench_smoke COMMAND kovar_ui_runtime_bench --smoke --json)
    set_tests_properties(kovar_ui_runtime_bench_smoke PROPERTIES TIMEOUT 60)
    if(KOVAR_UI_KOVAR_BIN)
        add_test(NAME kovar_ui_reactive_10k_bench COMMAND "${KOVAR_UI_KOVAR_BIN}" run
            "${CMAKE_CURRENT_SOURCE_DIR}/bench_ui_reactive_10k.kova")
        set_tests_properties(kovar_ui_reactive_10k_bench PROPERTIES
            TIMEOUT 60
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            ENVIRONMENT "KOVAR_CACHE_DIR=${PROJECT_BINARY_DIR}/.kovar-cache")
    endif()
endif()
