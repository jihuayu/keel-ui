add_library(kovar_ui_lowerer STATIC view_hir_lowerer.cpp state_snap.cpp ui_check.cpp)
target_include_directories(kovar_ui_lowerer PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(kovar_ui_lowerer PUBLIC kovar_view_backend)

add_library(kovar_ui_compiler_client STATIC kovar_client.cpp)
target_include_directories(kovar_ui_compiler_client PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(kovar_ui_compiler_client PRIVATE KOVAR_UI_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
if(KOVAR_UI_KOVAR_BIN)
    target_compile_definitions(kovar_ui_compiler_client PRIVATE KOVAR_UI_DEFAULT_KOVAR_BIN="${KOVAR_UI_KOVAR_BIN}")
endif()
target_link_libraries(kovar_ui_compiler_client PRIVATE kovar_obs kovar_ui_runtime)

add_executable(kovar-ui main.cpp ui_build.cpp ui_dev.cpp ui_package.cpp ui_run.cpp ui_sim.cpp
    ui_verify.cpp ui_fmt.cpp ui_lint.cpp ui_vocab.cpp ui_evidence.cpp ui_workbench_trace.cpp)
list(JOIN kovar_runtime_targets "\",\"" kovar_runtime_target_array)
target_compile_definitions(kovar-ui PRIVATE KOVAR_UI_SOURCE_ROOT="${PROJECT_SOURCE_DIR}" KOVAR_HAS_UI_SIM=1
    "KOVAR_UI_RUNTIME_TARGETS=\"${kovar_runtime_target_array}\"")
target_link_libraries(kovar-ui PRIVATE kovar_ui_compiler_client kovar_ui_lowerer kovar_ui_conformance
    kovar_dev kovar_ui_host_tui kovar_ui_workbench kovar_ui_runtime)
set_target_properties(kovar-ui PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
add_dependencies(kovar-ui kovar_kview_rt)
add_custom_command(TARGET kovar-ui POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${PROJECT_SOURCE_DIR}/conformance/fixtures"
        "${PROJECT_BINARY_DIR}/share/kovar-ui/conformance/fixtures")
install(TARGETS kovar-ui RUNTIME DESTINATION bin)
install(DIRECTORY "${PROJECT_SOURCE_DIR}/conformance/fixtures/"
    DESTINATION share/kovar-ui/conformance/fixtures)

# Include a small source distribution for Gradle builds from an installed CLI.
set(kovar_package_share share/kovar-ui)
install(DIRECTORY "${PROJECT_SOURCE_DIR}/packaging/android"
    DESTINATION "${kovar_package_share}/packaging"
    PATTERN ".gradle" EXCLUDE PATTERN ".cxx" EXCLUDE PATTERN ".kotlin" EXCLUDE
    PATTERN "build" EXCLUDE PATTERN "local.properties" EXCLUDE PATTERN ".gitignore" EXCLUDE
    PATTERN "androidTest" EXCLUDE)
install(DIRECTORY "${PROJECT_SOURCE_DIR}/include/kovar" DESTINATION "${kovar_package_share}/include")
install(DIRECTORY "${PROJECT_SOURCE_DIR}/src/ui_host/android/"
    DESTINATION "${kovar_package_share}/src/ui_host/android")
install(FILES "${PROJECT_SOURCE_DIR}/src/ui/agent_bridge.cpp" DESTINATION "${kovar_package_share}/src/ui")
install(FILES "${PROJECT_SOURCE_DIR}/src/obs/agent_stream.cpp" DESTINATION "${kovar_package_share}/src/obs")
install(FILES
    "${PROJECT_SOURCE_DIR}/src/view_backend/agent_schema.cpp"
    "${PROJECT_SOURCE_DIR}/src/view_backend/view_hir.cpp"
    "${PROJECT_SOURCE_DIR}/src/view_backend/kview_wire.cpp"
    "${PROJECT_SOURCE_DIR}/src/view_backend/kview_verifier.cpp"
    "${PROJECT_SOURCE_DIR}/src/view_backend/utf8.hpp"
    DESTINATION "${kovar_package_share}/src/view_backend")
