if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    if(CMAKE_OSX_SYSROOT MATCHES "[Ii][Pp]hone[Ss]imulator")
        set(KEEL_IOS_SIMULATOR "" CACHE STRING "Booted simulator UDID for executing UIKit tests")
        add_executable(keel_ui_host_ios_tests MACOSX_BUNDLE test_ui_host_ios.mm)
        target_compile_options(keel_ui_host_ios_tests PRIVATE -fobjc-arc)
        target_link_libraries(keel_ui_host_ios_tests PRIVATE keel_ui_host_ios)
        set_target_properties(keel_ui_host_ios_tests PROPERTIES MACOSX_BUNDLE_INFO_PLIST
            "${PROJECT_SOURCE_DIR}/packaging/apple/HostTests-Info.plist")
        if(KEEL_IOS_SIMULATOR)
            add_test(NAME keel_ui_host_ios_tests
                COMMAND bash "${PROJECT_SOURCE_DIR}/scripts/test_ios_host.sh"
                    "${KEEL_IOS_SIMULATOR}" "$<TARGET_BUNDLE_DIR:keel_ui_host_ios_tests>")
            set_tests_properties(keel_ui_host_ios_tests PROPERTIES TIMEOUT 90)
        endif()
    endif()
    return()
endif()

function(keel_ui_test target source)
    add_executable(${target} ${source})
    target_link_libraries(${target} PRIVATE ${ARGN})
    add_test(NAME ${target} COMMAND ${target})
endfunction()

set(KEEL_UI_SIM_CASE_RESULTS "${PROJECT_BINARY_DIR}/.keel-cache/sim-case-results.json")
set(KEEL_UI_SIM_EVIDENCE "${PROJECT_BINARY_DIR}/.keel-cache/ui-evidence.jsonl")

keel_ui_test(keel_ui_layout_parity_tests test_layout_parity.cpp keel_ui)
keel_ui_test(test_ui_host_android test_ui_host_android.cpp keel_ui_host_android)

keel_ui_test(keel_ui_conformance_tests test_ui_conformance.cpp keel_ui_conformance)
keel_ui_test(keel_ui_canvas_tests test_ui_canvas.cpp keel_ui PkgConfig::KEEL_CANVAS PkgConfig::KEEL_WEBP)
target_compile_definitions(keel_ui_conformance_tests PRIVATE
    KEEL_UI_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

add_executable(test_ui_package_cli test_ui_package_cli.cpp)
target_include_directories(test_ui_package_cli PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(test_ui_package_cli PRIVATE keel_ui_compiler_client)
add_dependencies(test_ui_package_cli keel-ui)
add_test(NAME test_ui_package_cli COMMAND test_ui_package_cli "$<TARGET_FILE:keel-ui>")

add_executable(test_ui_verify_cli test_ui_verify_cli.cpp)
target_compile_definitions(test_ui_verify_cli PRIVATE
    KEEL_UI_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_include_directories(test_ui_verify_cli PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(test_ui_verify_cli PRIVATE keel_ui_compiler_client keel_ui_conformance)
add_dependencies(test_ui_verify_cli keel-ui)
add_test(NAME keel_ui_verify_cli COMMAND test_ui_verify_cli "$<TARGET_FILE:keel-ui>")

add_test(NAME keel_ui_verify_settings COMMAND "$<TARGET_FILE:keel-ui>" verify
    --fixtures "${PROJECT_SOURCE_DIR}/conformance/fixtures"
    --evidence "${KEEL_UI_SIM_EVIDENCE}"
    --host-binary "sim=$<TARGET_FILE:keel_ui_sim_pipeline_tests>"
    --require-hosts sim --format=json)
set_tests_properties(keel_ui_verify_settings PROPERTIES
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    FIXTURES_REQUIRED keel_ui_sim_case_results
    DEPENDS keel_ui_record_sim_evidence)

foreach(suite IN ITEMS dev_redbox_stream dev_fast_refresh dev_daemon)
    keel_ui_test(keelc_${suite}_tests test_${suite}.cpp keel_dev Threads::Threads)
endforeach()
set_tests_properties(keelc_dev_daemon_tests PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")

keel_ui_test(keelc_view_wire_tests test_view_wire.cpp keel_view_backend)
keel_ui_test(keelc_agent_schema_tests test_agent_schema.cpp keel_view_backend)
keel_ui_test(keelc_view_ssr_html_tests test_view_ssr_html.cpp keel_view_backend)
add_executable(keel_ui_evidence_tests test_ui_evidence.cpp)
target_link_libraries(keel_ui_evidence_tests PRIVATE keel_ui)
add_dependencies(keel_ui_evidence_tests keel-ui)
add_test(NAME keel_ui_evidence_tests COMMAND keel_ui_evidence_tests "$<TARGET_FILE:keel-ui>")
keel_ui_test(keel_ui_shader_tests test_ui_shader.cpp keel_ui keel_ui_compiler_client)
target_compile_definitions(keelc_view_ssr_html_tests PRIVATE $<$<CONFIG:Release>:KEEL_SSR_BENCHMARK>)
keel_ui_test(keel_ui_web_publish_tests test_web_publish.cpp)
target_include_directories(keel_ui_web_publish_tests PRIVATE "${PROJECT_SOURCE_DIR}/tools/keel_ui")
keel_ui_test(keelc_rt_kview_vm_tests test_rt_kview_vm.cpp keel_kview_rt keel_view_backend Threads::Threads)
keel_ui_test(keelc_ed25519_sandbox_tests test_ed25519_sandbox.cpp keel_kview_rt)
keel_ui_test(test_keel_ui_lowerer test_keel_ui_lowerer.cpp keel_ui_lowerer keel_ui keel_kview_rt)
add_executable(keel_ui_sim_pipeline_tests test_ui_sim_pipeline.cpp)
target_link_libraries(keel_ui_sim_pipeline_tests PRIVATE keel_ui keel_ui_conformance)
target_compile_definitions(keel_ui_sim_pipeline_tests PRIVATE
    KEEL_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
add_test(NAME keel_ui_sim_pipeline_tests
    COMMAND keel_ui_sim_pipeline_tests --case-results "${KEEL_UI_SIM_CASE_RESULTS}")
set_tests_properties(keel_ui_sim_pipeline_tests PROPERTIES
    FIXTURES_SETUP keel_ui_sim_case_results)
add_test(NAME keel_ui_record_sim_evidence COMMAND "$<TARGET_FILE:keel-ui>" verify
    --fixtures "${PROJECT_SOURCE_DIR}/conformance/fixtures"
    --evidence "${KEEL_UI_SIM_EVIDENCE}"
    --case-results "sim=${KEEL_UI_SIM_CASE_RESULTS}"
    --record-host sim
    --host-binary "sim=$<TARGET_FILE:keel_ui_sim_pipeline_tests>"
    --format=json)
set_tests_properties(keel_ui_record_sim_evidence PROPERTIES
    FIXTURES_REQUIRED keel_ui_sim_case_results
    DEPENDS keel_ui_sim_pipeline_tests)
add_executable(keel_ui_sim_agent_cli_tests
    test_ui_sim_agent_cli.cpp "${PROJECT_SOURCE_DIR}/tools/keel_ui/ui_sim.cpp"
    "${PROJECT_SOURCE_DIR}/tools/keel_ui/ui_workbench_trace.cpp")
target_compile_definitions(keel_ui_sim_agent_cli_tests PRIVATE KEEL_HAS_UI_SIM=1)
target_include_directories(keel_ui_sim_agent_cli_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/tools/keel_ui")
target_link_libraries(keel_ui_sim_agent_cli_tests PRIVATE keel_ui_compiler_client keel_ui_workbench)
add_test(NAME keel_ui_sim_agent_cli_tests COMMAND keel_ui_sim_agent_cli_tests)
keel_ui_test(keel_ui_agent_bridge_tests test_ui_agent_bridge.cpp keel_ui keel_ui_compiler_client Threads::Threads)
keel_ui_test(keel_ui_agent_cohabitation_tests test_agent_cohabitation.cpp keel_ui)
set_tests_properties(keel_ui_agent_bridge_tests keel_ui_agent_cohabitation_tests PROPERTIES TIMEOUT 30)
add_executable(keel_ui_clock_controller_tests test_ui_clock_controller.cpp)
target_link_libraries(keel_ui_clock_controller_tests PRIVATE keel_ui_compiler_client)
add_test(NAME keel_ui_clock_controller_tests COMMAND keel_ui_clock_controller_tests
    "${PROJECT_SOURCE_DIR}" "${KEEL_UI_KEELC}")
set_tests_properties(keel_ui_clock_controller_tests PROPERTIES
    TIMEOUT 60 ENVIRONMENT "KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
keel_ui_test(keel_ui_gpu_view_tests test_ui_gpu_view.cpp keel_ui_host_win32 Threads::Threads)
keel_ui_test(keel_ui_workbench_tests test_ui_workbench.cpp keel_ui_workbench)
foreach(scenario IN ITEMS data-table diff-view)
    add_test(NAME keel_ui_trace_${scenario}
        COMMAND "$<TARGET_FILE:keel-ui>" sim --trace --workbench ${scenario})
endforeach()
set_tests_properties(keel_ui_gpu_view_tests PROPERTIES TIMEOUT 20)
if(KEEL_ENABLE_GTK4_NATIVE)
    target_link_libraries(keel_ui_gpu_view_tests PRIVATE keel_ui_host_gtk4)
endif()
add_executable(keel_ui_host_tui_tests test_ui_host_tui.cpp)
target_link_libraries(keel_ui_host_tui_tests PRIVATE
    keel_ui_host_tui keel_ui_compiler_client Threads::Threads)
add_dependencies(keel_ui_host_tui_tests keel-ui)
add_test(NAME keel_ui_host_tui_tests COMMAND keel_ui_host_tui_tests)
add_test(NAME keel_ui_run_tui_tests COMMAND keel_ui_host_tui_tests "$<TARGET_FILE:keel-ui>")
set_tests_properties(keel_ui_host_tui_tests keel_ui_run_tui_tests PROPERTIES TIMEOUT 20)
if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(keel_ui_host_tui_tests PRIVATE KEEL_TUI_TEST_PTY=1)
    if(NOT APPLE)
        target_link_libraries(keel_ui_host_tui_tests PRIVATE util)
    endif()
endif()

keel_ui_test(keel_ui_host_gpui_tests test_ui_host_gpui.cpp keel_ui_host_gpui)
set_tests_properties(keel_ui_host_gpui_tests PROPERTIES TIMEOUT 20)

keel_ui_test(keel_ui_host_gtk4_tests test_ui_host_gtk4.cpp keel_ui_host_gtk4)
keel_ui_test(keel_ui_host_win32_tests test_ui_host_win32.cpp keel_ui_host_win32)
target_compile_definitions(keel_ui_host_win32_tests PRIVATE
    KEEL_UI_FIXTURES_DIR="${PROJECT_SOURCE_DIR}/conformance/fixtures")
if(APPLE)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set_source_files_properties(test_ui_gpu_view.cpp PROPERTIES LANGUAGE OBJCXX)
    target_compile_options(keel_ui_gpu_view_tests PRIVATE -fobjc-arc)
    target_link_libraries(keel_ui_gpu_view_tests PRIVATE keel_ui_host_macos)
    keel_ui_test(keel_ui_host_macos_tests test_ui_host_macos.mm keel_ui_host_macos)
    add_test(NAME inspect-public-api-hosts COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/scripts/inspect-public-api"
        "$<TARGET_FILE:keel_ui_host_macos>" "$<TARGET_FILE:keel_ui>" "$<TARGET_FILE:keel_ui_host_macos_tests>")
    target_compile_options(keel_ui_host_macos_tests PRIVATE -fobjc-arc)
    target_compile_definitions(keel_ui_host_macos_tests PRIVATE
        KEEL_UI_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
endif()

add_executable(test_keel_ui_cli test_keel_ui_cli.cpp)
target_link_libraries(test_keel_ui_cli PRIVATE keel_ui_compiler_client keel_view_backend keel_obs Threads::Threads)
add_dependencies(test_keel_ui_cli keel-ui keel_ui_sim)
add_test(NAME test_keel_ui_cli_mock COMMAND test_keel_ui_cli --mock "$<TARGET_FILE:keel-ui>")

add_executable(keelc_ui_fmt_lint_tests test_ui_fmt_lint.cpp)
target_include_directories(keelc_ui_fmt_lint_tests PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_compile_definitions(keelc_ui_fmt_lint_tests PRIVATE
    KEEL_UI_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
target_link_libraries(keelc_ui_fmt_lint_tests PRIVATE keel_ui_compiler_client)
add_dependencies(keelc_ui_fmt_lint_tests keel-ui)

add_executable(keel_stage1_state_snap_migration test_stage1_state_snap_migration.cpp)
target_link_libraries(keel_stage1_state_snap_migration PRIVATE keel_dev keel_ui_runtime)

if(KEEL_UI_KEELC)
    set(canvas_link_args "--link-lib=$<TARGET_LINKER_FILE:keel_canvas>")
    if(APPLE)
        list(APPEND canvas_link_args "--link-lib=-Wl,-rpath,$<TARGET_FILE_DIR:keel_canvas>")
    elseif(UNIX)
        list(APPEND canvas_link_args "--link-lib=--rpath=$<TARGET_FILE_DIR:keel_canvas>")
    endif()
    add_test(NAME keelc_ui_canvas COMMAND "${KEEL_UI_KEELC}" run
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/ui_canvas.keel" ${canvas_link_args})
    set_tests_properties(keelc_ui_canvas PROPERTIES
        TIMEOUT 60
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        ENVIRONMENT "KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
    if(WIN32)
        string(REPLACE ";" "\\;" canvas_test_path "$ENV{PATH}")
        set_property(TEST keelc_ui_canvas APPEND PROPERTY
            ENVIRONMENT "PATH=$<TARGET_FILE_DIR:keel_canvas>\\;${canvas_test_path}")
    endif()
    add_test(NAME keel_ui_shader_cli COMMAND keel_ui_shader_tests "$<TARGET_FILE:keel-ui>")
    set_tests_properties(keel_ui_shader_cli PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        ENVIRONMENT "KEELC_BIN=${KEEL_UI_KEELC};KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
    add_test(NAME keel_ui_agent_keel_tests COMMAND keel_ui_agent_bridge_tests --keel
        "${PROJECT_SOURCE_DIR}" "${KEEL_UI_KEELC}")
    set_tests_properties(keel_ui_agent_keel_tests PROPERTIES
        TIMEOUT 60 ENVIRONMENT "KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
    add_test(NAME test_keel_ui_cli COMMAND test_keel_ui_cli
        "$<TARGET_FILE:keel-ui>" "${KEEL_UI_KEELC}" "$<TARGET_FILE:keel_ui_sim>")
    set_tests_properties(test_keel_ui_cli PROPERTIES TIMEOUT 120)
    add_test(NAME keelc_ui_fmt_lint_tests COMMAND keelc_ui_fmt_lint_tests
        "${KEEL_UI_KEELC}" "$<TARGET_FILE:keel-ui>")
set_tests_properties(keelc_ui_fmt_lint_tests PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME keelc_stage1_ui_views COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_stage1_ui_views.py"
        "${KEEL_UI_KEELC}" "$<TARGET_FILE:keelc_view_wire_tests>"
        "${CMAKE_CURRENT_SOURCE_DIR}/stage1_conformance" "$<TARGET_FILE:keel-ui>")
    add_test(NAME keelc_stage1_state_snap COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_stage1_state_snap.py"
        "${KEEL_UI_KEELC}" "$<TARGET_FILE:keel_stage1_state_snap_migration>" "$<TARGET_FILE:keel-ui>")
    set_tests_properties(keelc_stage1_ui_views keelc_stage1_state_snap PROPERTIES
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME keelc_kview_runtime_link COMMAND "${KEEL_UI_KEELC}" run
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/kview_runtime_link.keel"
        "--link-lib=$<TARGET_FILE:keel_kview_rt>")
    set_tests_properties(test_keel_ui_cli keelc_ui_fmt_lint_tests keelc_stage1_ui_views
        keelc_stage1_state_snap keelc_kview_runtime_link PROPERTIES
        ENVIRONMENT "KEELC_BIN=${KEEL_UI_KEELC};KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
    set_property(TEST test_keel_ui_cli APPEND PROPERTY
        ENVIRONMENT "KEEL_TOOL_PATH=$<TARGET_FILE_DIR:keel-ui>")
    add_test(NAME keelc_ui_gpu_view COMMAND "${KEEL_UI_KEELC}" run
        "${CMAKE_CURRENT_SOURCE_DIR}/stage1_conformance/ui_gpu_view.keel")
    set_tests_properties(keelc_ui_gpu_view PROPERTIES
        ENVIRONMENT "KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
    add_test(NAME keelc_ui_hatch_check COMMAND "${KEEL_UI_KEELC}" check
        "${CMAKE_CURRENT_SOURCE_DIR}/stage1_conformance/ui_hatch.keel")
    set_tests_properties(keelc_ui_hatch_check PROPERTIES
        ENVIRONMENT "KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
    add_test(NAME keelc_ui_workbench COMMAND "${KEEL_UI_KEELC}" run
        "${CMAKE_CURRENT_SOURCE_DIR}/stage1_conformance/ui_workbench.keel")
    set_tests_properties(keelc_ui_workbench PROPERTIES
        ENVIRONMENT "KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
    add_test(NAME keelc_ui_workbench_table COMMAND "${KEEL_UI_KEELC}" run
        "${CMAKE_CURRENT_SOURCE_DIR}/stage1_conformance/ui_workbench_table.keel")
    set_tests_properties(keelc_ui_workbench_table PROPERTIES
        ENVIRONMENT "KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
    add_test(NAME keelc_stage1_ui_rx_selector COMMAND "${CMAKE_COMMAND}" -E env "KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache" "${KEEL_UI_KEELC}" run "${CMAKE_CURRENT_SOURCE_DIR}/stage1_conformance/ui_rx_selector.keel")
    add_test(NAME keelc_stage1_ui_behaviors_base COMMAND "${KEEL_UI_KEELC}" run
        "${CMAKE_CURRENT_SOURCE_DIR}/stage1_conformance/ui_behaviors_base.keel")
    set_tests_properties(keelc_stage1_ui_behaviors_base PROPERTIES
        TIMEOUT 60 ENVIRONMENT "KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
    add_test(NAME keelc_showcase_app COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_showcase.py" "$<TARGET_FILE:keel-ui>"
        "${PROJECT_SOURCE_DIR}/examples/showcase" "${KEEL_UI_KEELC}")
    set_tests_properties(keelc_showcase_app PROPERTIES
        TIMEOUT 120
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        ENVIRONMENT "KEELC_BIN=${KEEL_UI_KEELC};KEEL_CACHE_DIR=${PROJECT_BINARY_DIR}/.keel-cache")
endif()

find_program(KEEL_NODE_EXECUTABLE NAMES node nodejs)
if(KEEL_NODE_EXECUTABLE)
    add_test(NAME keelc_wasm_ui_shader COMMAND "${KEEL_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/wasm/test_wasm_ui_shader.mjs")
    add_test(NAME keelc_wasm_ui_resume COMMAND "${KEEL_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/wasm/test_wasm_ui_resume.mjs")
    set_tests_properties(keelc_wasm_ui_resume PROPERTIES
        ENVIRONMENT "KEEL_SSR_TEST_BINARY=$<TARGET_FILE:keelc_view_ssr_html_tests>")
endif()

find_program(KEEL_LAYOUT_BROWSER NAMES chromium chromium-browser google-chrome "Google Chrome" chrome.exe
    PATHS "/Applications/Google Chrome.app/Contents/MacOS"
    DOC "Chromium-compatible browser for the live layout parity test")
if(KEEL_LAYOUT_BROWSER)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME keel_ui_layout_browser_parity COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_layout_browser.py"
            "$<TARGET_FILE:keel_ui_layout_parity_tests>" "${KEEL_LAYOUT_BROWSER}")
        set_tests_properties(keel_ui_layout_browser_parity PROPERTIES TIMEOUT 45)
    endif()
endif()
