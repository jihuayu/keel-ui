add_library(keel_ui_lowerer STATIC view_hir_lowerer.cpp state_snap.cpp ui_check.cpp)
target_include_directories(keel_ui_lowerer PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(keel_ui_lowerer PUBLIC keel_view_backend)

add_library(keel_ui_compiler_client STATIC keelc_client.cpp)
target_include_directories(keel_ui_compiler_client PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(keel_ui_compiler_client PRIVATE KEEL_UI_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
if(KEEL_UI_KEELC)
    target_compile_definitions(keel_ui_compiler_client PRIVATE KEEL_UI_DEFAULT_KEELC="${KEEL_UI_KEELC}")
endif()
target_link_libraries(keel_ui_compiler_client PRIVATE keel_obs keel_ui_runtime)

add_executable(keel-ui main.cpp ui_build.cpp ui_dev.cpp ui_run.cpp ui_sim.cpp ui_verify.cpp ui_fmt.cpp
    ui_lint.cpp ui_vocab.cpp ui_evidence.cpp ui_workbench_trace.cpp)
list(JOIN keel_runtime_targets "\",\"" keel_runtime_target_array)
target_compile_definitions(keel-ui PRIVATE KEEL_UI_SOURCE_ROOT="${PROJECT_SOURCE_DIR}" KEEL_HAS_UI_SIM=1
    "KEEL_UI_RUNTIME_TARGETS=\"${keel_runtime_target_array}\"")
target_link_libraries(keel-ui PRIVATE keel_ui_compiler_client keel_ui_lowerer keel_ui_conformance
    keel_dev keel_ui_host_tui keel_ui_workbench keel_ui_runtime)
set_target_properties(keel-ui PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
add_dependencies(keel-ui keel_kview_rt)
add_custom_command(TARGET keel-ui POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${PROJECT_SOURCE_DIR}/conformance/fixtures"
        "${PROJECT_BINARY_DIR}/share/keel-ui/conformance/fixtures")
install(TARGETS keel-ui RUNTIME DESTINATION bin)
install(DIRECTORY "${PROJECT_SOURCE_DIR}/conformance/fixtures/"
    DESTINATION share/keel-ui/conformance/fixtures)
