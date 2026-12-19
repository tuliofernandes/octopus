cmake_minimum_required(VERSION 3.25)

include(Catch)

add_executable(octopus_tests)
target_sources(octopus_tests PRIVATE
        cli/ask_test.cpp
        cli/chat_test.cpp
        cli/cli_test.cpp
        cli/input_editor_test.cpp
        cli/terminal_input_test.cpp
        cli/terminal_renderer_test.cpp
        cli/tool_approval_test.cpp
        inference/completion_test.cpp
        llm/runtime_test.cpp
        models/alibaba/qwen3_5/integration_test.cpp
        smoke/public_header_compatibility_test.cpp
        smoke/smoke_test.cpp)
target_include_directories(octopus_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(octopus_tests PRIVATE
        Catch2::Catch2WithMain
        octopus_cli_modes
        octopus_model_alibaba_qwen35)
target_compile_features(octopus_tests PRIVATE cxx_std_17)
target_compile_options(octopus_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)

catch_discover_tests(octopus_tests)

# Explicit opt-in probe for real GGUF template rendering. It is intentionally
# excluded from the model-free default build and CTest discovery.
add_executable(octopus_model_template_probe EXCLUDE_FROM_ALL
        integration/model_template_probe.cpp)
target_link_libraries(octopus_model_template_probe PRIVATE
        octopus_inference_llama_cpp)
target_compile_features(octopus_model_template_probe PRIVATE cxx_std_17)
target_compile_options(octopus_model_template_probe PRIVATE
        -Wall -Wextra -Wpedantic -Werror)

# Explicit opt-in probe for real completion behavior and local performance
# gates. It requires a model path and is excluded from model-free CTest.
add_executable(octopus_model_completion_probe EXCLUDE_FROM_ALL
        integration/model_completion_probe.cpp)
target_link_libraries(octopus_model_completion_probe PRIVATE
        octopus_cli_modes
        octopus_model_alibaba_qwen35
        octopus_inference_llama_cpp)
target_compile_features(octopus_model_completion_probe PRIVATE cxx_std_17)
target_compile_options(octopus_model_completion_probe PRIVATE
        -Wall -Wextra -Wpedantic -Werror)

get_property(tool_conformance_sources GLOBAL PROPERTY OCTOPUS_TOOL_CONFORMANCE_SOURCES)
get_property(tool_identities GLOBAL PROPERTY OCTOPUS_TOOL_IDENTITIES)
add_executable(octopus_tool_tests tool/tool_test.cpp tool/schema_test.cpp tool/activity_test.cpp
        tool/support/conformance.cpp tool/conformance_test.cpp infra_http_test.cpp ${tool_conformance_sources})
target_include_directories(octopus_tool_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_dependencies(octopus_tool_tests ${OCTOPUS_TOOL_TARGETS})
foreach(identity IN LISTS tool_identities)
        add_test(NAME tool-conformance-${identity}
                COMMAND octopus_tool_tests "[tool-conformance][${identity}]")
        set_tests_properties(tool-conformance-${identity} PROPERTIES TIMEOUT 20)
endforeach()
target_sources(octopus_tool_tests PRIVATE
        ../src/tool/web/search/engines/composition.cpp
        ../src/tool/web/search/engines/duckduckgo/duckduckgo.cpp
        ../src/tool/web/search/engines/tavily/tavily.cpp
        ../tests/tools/web/search/tavily_test.cpp
        ../tests/tools/web/search/composite_test.cpp)
target_include_directories(octopus_tool_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(octopus_tool_tests PRIVATE octopus_tool octopus_web_search_domain Catch2::Catch2WithMain octopus_infra_web octopus_infra_os LibXml2::LibXml2)
target_compile_features(octopus_tool_tests PRIVATE cxx_std_17)
target_compile_definitions(octopus_tool_tests PRIVATE TOOL_RESOURCE_ROOT="${CMAKE_BINARY_DIR}/share/octopus/tools" TOOL_MODULE_SUFFIX="${CMAKE_SHARED_MODULE_SUFFIX}")
catch_discover_tests(octopus_tool_tests PROPERTIES TIMEOUT 20)
target_sources(octopus_tests PRIVATE chat/runtime_test.cpp)
target_link_libraries(octopus_tests PRIVATE octopus_chat)

add_subdirectory(eval)

add_executable(octopus_tool_call_probe EXCLUDE_FROM_ALL integration/tool_call_probe.cpp)
add_dependencies(octopus_tool_call_probe ${OCTOPUS_TOOL_TARGETS})
target_include_directories(octopus_tool_call_probe PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(octopus_tool_call_probe PRIVATE octopus_chat octopus_cli_modes octopus_model_alibaba_qwen35 octopus_inference_llama_cpp)
target_compile_features(octopus_tool_call_probe PRIVATE cxx_std_17)
target_compile_options(octopus_tool_call_probe PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_library(octopus_legacy_tool MODULE tool/legacy_module_fixture.cpp)
target_include_directories(octopus_legacy_tool PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(octopus_legacy_tool PRIVATE nlohmann_json::nlohmann_json)
add_dependencies(octopus_tool_tests octopus_legacy_tool)
target_compile_definitions(octopus_tool_tests PRIVATE LEGACY_MODULE_PATH="$<TARGET_FILE:octopus_legacy_tool>")
add_executable(octopus_process_fixture ../tests/tools/os/exec/process_fixture.cpp)
add_dependencies(octopus_tool_tests octopus_process_fixture)
target_compile_definitions(octopus_tool_tests PRIVATE PROCESS_FIXTURE="$<TARGET_FILE:octopus_process_fixture>")
add_dependencies(octopus_tests ${OCTOPUS_TOOL_TARGETS} octopus_process_fixture)
target_compile_definitions(octopus_tests PRIVATE TOOL_RESOURCE_ROOT="${CMAKE_BINARY_DIR}/share/octopus/tools" PROCESS_FIXTURE="$<TARGET_FILE:octopus_process_fixture>")


add_library(octopus_invalid_output_tool MODULE tool/fixtures/invalid_output/main.cpp)
target_include_directories(octopus_invalid_output_tool PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_compile_features(octopus_invalid_output_tool PRIVATE cxx_std_17)
target_link_libraries(octopus_invalid_output_tool PRIVATE nlohmann_json::nlohmann_json)
set(fixture_root "${CMAKE_CURRENT_BINARY_DIR}/tool-fixtures")
set_target_properties(octopus_invalid_output_tool PROPERTIES PREFIX "" OUTPUT_NAME "tool"
        LIBRARY_OUTPUT_DIRECTORY "${fixture_root}/test/invalid_output")
configure_file(tool/fixtures/invalid_output/manifest.json
        "${fixture_root}/test/invalid_output/manifest.json" COPYONLY)
add_dependencies(octopus_tool_tests octopus_invalid_output_tool)
target_compile_definitions(octopus_tool_tests PRIVATE CONFORMANCE_FIXTURE_ROOT="${fixture_root}")
add_test(NAME tool-conformance-missing-cases
        COMMAND ${CMAKE_COMMAND} "-DTOOL_TEST_EXECUTABLE=$<TARGET_FILE:octopus_tool_tests>"
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/tool_conformance_gate_test.cmake)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME ipc-harness
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/ipc/harness_test.py)
add_test(NAME installed-octo-smoke
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/ipc/install_test.py
                ${CMAKE_COMMAND} ${CMAKE_BINARY_DIR} "$<CONFIG>" ${CMAKE_SHARED_MODULE_SUFFIX}
                $<TARGET_FILE:octopus_remote_fixture>)
add_test(NAME ipc-endpoint
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/ipc/endpoint_test.py
                $<TARGET_FILE:octopusd> $<TARGET_FILE:octo>)
add_test(NAME ipc-exec-context COMMAND octopus_tool_tests "[exec-context]")
add_executable(octopus_remote_fixture daemon/remote_fixture.cpp)
target_link_libraries(octopus_remote_fixture PRIVATE octopus_daemon_service octopus_model_alibaba_qwen35)
target_compile_options(octopus_remote_fixture PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_dependencies(octopus_remote_fixture ${OCTOPUS_TOOL_TARGETS})
set_target_properties(octopus_remote_fixture PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_test(NAME ipc-remote
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/daemon/remote_test.py
                $<TARGET_FILE:octopus_remote_fixture> $<TARGET_FILE:octo>
                ${CMAKE_BINARY_DIR}/share/octopus/tools
                ${CMAKE_CURRENT_BINARY_DIR}/stateful-fixtures)
add_test(NAME ipc-start
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/ipc/start_test.py)

add_executable(octopus_ipc_tests ipc/protocol_test.cpp)
target_link_libraries(octopus_ipc_tests PRIVATE octopus_ipc Catch2::Catch2WithMain)
target_compile_options(octopus_ipc_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
catch_discover_tests(octopus_ipc_tests TEST_PREFIX ipc-codec-)

add_executable(octopus_resume_monitor_tests daemon/resume_monitor_test.cpp)
target_link_libraries(octopus_resume_monitor_tests PRIVATE octopus_daemon_service Catch2::Catch2WithMain)
target_compile_options(octopus_resume_monitor_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
catch_discover_tests(octopus_resume_monitor_tests TEST_PREFIX ipc-resume-)

add_executable(octopus_worker_tests daemon/inference_worker_test.cpp)
target_include_directories(octopus_worker_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(octopus_worker_tests PRIVATE octopus_inference_worker Catch2::Catch2)
target_compile_options(octopus_worker_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_test(NAME ipc-worker COMMAND octopus_worker_tests)
set_tests_properties(ipc-harness ipc-endpoint ipc-exec-context ipc-remote ipc-start
        ipc-worker installed-octo-smoke PROPERTIES TIMEOUT 45)

find_program(OPENSSL_EXECUTABLE NAMES openssl REQUIRED)
add_test(NAME web-search-http-fixture
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/support/https_fixture.py
                --openssl ${OPENSSL_EXECUTABLE} $<TARGET_FILE:octopus_tool_tests> "[web.search.http]")
set_tests_properties(web-search-http-fixture PROPERTIES TIMEOUT 30)

add_executable(octopus_web_search_probe EXCLUDE_FROM_ALL integration/web_search_probe.cpp)
add_dependencies(octopus_web_search_probe ${OCTOPUS_TOOL_TARGETS})
target_sources(octopus_web_search_probe PRIVATE
        ../src/tool/web/search/engines/duckduckgo/duckduckgo.cpp)
target_include_directories(octopus_web_search_probe PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(octopus_web_search_probe PRIVATE octopus_chat octopus_cli_modes
        octopus_model_alibaba_qwen35 octopus_inference_llama_cpp llama octopus_web_search_domain octopus_infra_web LibXml2::LibXml2)
target_compile_features(octopus_web_search_probe PRIVATE cxx_std_17)
target_compile_options(octopus_web_search_probe PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(octopus_web_search_domain_tests
        ../tests/tools/web/search/domain_test.cpp
        ../tests/tools/web/search/helpers/validators_test.cpp
        ../tests/tools/web/search/helpers/normalizers_test.cpp
        ../tests/tools/web/search/helpers/errors_test.cpp
        ../tests/tools/web/search/helpers/responses_test.cpp
)
target_include_directories(octopus_web_search_domain_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(octopus_web_search_domain_tests PRIVATE octopus_web_search_domain Catch2::Catch2WithMain)
target_compile_definitions(octopus_web_search_domain_tests PRIVATE SOURCE_TOOL_ROOT="${PROJECT_SOURCE_DIR}/src/tool")
target_compile_features(octopus_web_search_domain_tests PRIVATE cxx_std_17)
target_compile_options(octopus_web_search_domain_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_test(NAME web-search-domain-dip
        COMMAND octopus_web_search_domain_tests "[web.search.domain]")
set_tests_properties(web-search-domain-dip PROPERTIES TIMEOUT 20)

add_executable(octopus_web_search_module_probe EXCLUDE_FROM_ALL
        integration/web_search_module_probe.cpp)
add_dependencies(octopus_web_search_module_probe ${OCTOPUS_TOOL_TARGETS})
target_link_libraries(octopus_web_search_module_probe PRIVATE octopus_tool)
target_compile_features(octopus_web_search_module_probe PRIVATE cxx_std_17)
target_compile_options(octopus_web_search_module_probe PRIVATE -Wall -Wextra -Wpedantic -Werror)

foreach(mode stateful stateful_incomplete)
        add_library(octopus_${mode}_tool MODULE tool/fixtures/stateful/main.cpp)
        target_include_directories(octopus_${mode}_tool PRIVATE ${PROJECT_SOURCE_DIR}/include)
        target_compile_features(octopus_${mode}_tool PRIVATE cxx_std_17)
        target_link_libraries(octopus_${mode}_tool PRIVATE nlohmann_json::nlohmann_json)
        set_target_properties(octopus_${mode}_tool PROPERTIES PREFIX "" OUTPUT_NAME "tool"
                LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${mode}-fixtures/test/stateful")
        configure_file(tool/fixtures/stateful/manifest.json
                "${CMAKE_CURRENT_BINARY_DIR}/${mode}-fixtures/test/stateful/manifest.json" COPYONLY)
        add_dependencies(octopus_tool_tests octopus_${mode}_tool)
endforeach()
add_dependencies(octopus_remote_fixture octopus_stateful_tool)
target_compile_definitions(octopus_stateful_incomplete_tool PRIVATE OCTOPUS_STATEFUL_FIXTURE_INCOMPLETE=1)
target_compile_definitions(octopus_tool_tests PRIVATE
        STATEFUL_FIXTURE_ROOT="${CMAKE_CURRENT_BINARY_DIR}/stateful-fixtures"
        STATEFUL_INCOMPLETE_FIXTURE_ROOT="${CMAKE_CURRENT_BINARY_DIR}/stateful_incomplete-fixtures")

# Compile opt-in executables without requiring a model or making network requests.
add_custom_target(check-optional-probes
        COMMAND ${CMAKE_COMMAND} "-DRUNNER=$<TARGET_FILE:octopus_gguf_baseline>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/eval/gguf_unavailable_test.cmake"
        DEPENDS octopus_model_template_probe octopus_model_completion_probe octopus_tool_call_probe
                octopus_web_search_probe octopus_web_search_module_probe octopus_gguf_baseline
        VERBATIM)
