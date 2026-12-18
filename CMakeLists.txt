cmake_minimum_required(VERSION 3.25)

project(octopus
        VERSION 1.0.0
        DESCRIPTION "A local-first C++ CLI AI agent based on llama.cpp"
        LANGUAGES CXX)

# Export compile commands for use with clangd
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_program(CLANG_FORMAT_EXE NAMES clang-format)

set(OCTOPUS_FORMAT_SOURCES
        src/tool/web/search/engine.hpp
        src/tool/web/search/search.hpp
        src/tool/web/search/search.cpp
        src/tool/web/search/helpers/validators.hpp
        src/tool/web/search/helpers/validators.cpp
        src/tool/web/search/helpers/normalizers.hpp
        src/tool/web/search/helpers/normalizers.cpp
        src/tool/web/search/helpers/errors.hpp
        src/tool/web/search/helpers/errors.cpp
        src/tool/web/search/helpers/responses.hpp
        src/tool/web/search/helpers/responses.cpp
        src/tool/web/search/helpers/timestamps.hpp
        src/tool/web/search/helpers/timestamps.cpp
        src/tool/web/search/http.hpp
        include/octopus/infra/web/http.hpp
        include/octopus/infra/web/url.hpp
        include/octopus/infra/web/http_date.hpp
        src/tool/web/search/composition.hpp
        src/tool/web/search/engines/composition.cpp
        src/tool/web/search/engines/duckduckgo/duckduckgo.hpp
        src/tool/web/search/engines/duckduckgo/duckduckgo.cpp
        src/tool/web/search/engines/tavily/tavily.hpp
        src/tool/web/search/engines/tavily/tavily.cpp
        src/infra/web/curl.cpp
        src/infra/web/url.cpp
        src/infra/web/http_date.cpp
        src/tool/web/search/main.cpp
        tests/tools/web/search/search_test.cpp
        tests/tools/web/search/tavily_test.cpp
        tests/tools/web/search/composite_test.cpp
        tests/tools/web/search/domain_test.cpp
        tests/tools/web/search/helpers/validators_test.cpp
        tests/tools/web/search/helpers/normalizers_test.cpp
        tests/tools/web/search/helpers/errors_test.cpp
        tests/tools/web/search/helpers/responses_test.cpp
        include/octopus/tool/security.hpp
        src/tool/security.cpp
        include/octopus/cli/tool_approval.hpp
        src/cli/terminal/tool_approval.cpp
        test/cli/tool_approval_test.cpp
        test/tool/support/conformance.hpp
        test/tool/support/conformance.cpp
        test/tool/conformance_test.cpp
        test/tool/fixtures/invalid_output/main.cpp
        test/tool/fixtures/stateful/main.cpp
        include/octopus/chat/instructions.hpp
        src/chat/instructions/builtin.cpp
        src/chat/instructions/tools.cpp
        src/chat/instructions/turn.cpp
        include/octopus/chat/runtime.hpp
        src/chat/runtime.cpp
        src/chat/search_turn_policy.hpp
        src/chat/search_turn_policy.cpp
        src/chat/turn_finalization.hpp
        src/chat/turn_finalization.cpp
        include/octopus/chat/request.hpp
        src/chat/turn_request.hpp
        src/chat/turn_request.cpp
        src/chat/tool_batch.hpp
        src/chat/tool_batch.cpp
        test/chat/runtime_test.cpp
        include/octopus/core/cancellation.hpp
        include/octopus/tool/activity.hpp
        test/infra_http_test.cpp
        test/tool/activity_test.cpp
        test/tool/legacy_module_fixture.cpp
        src/tool/os/exec/main.cpp
        include/octopus/infra/os/process.hpp
        src/infra/os/process_posix.cpp
        tests/tools/os/exec/exec_test.cpp
        tests/tools/os/exec/process_fixture.cpp
        include/octopus/tool/tool.hpp
        src/tool/schema.hpp
        src/tool/schema.cpp
        test/tool/schema_test.cpp
        src/tool/tool.cpp
        src/tool/manifest.cpp
        src/tool/loader.cpp
        include/octopus/tool/module.hpp
        src/tool/misc/hello_world/main.cpp
        tests/tools/misc/hello_world/hello_world_test.cpp
        include/octopus/tool/resources.hpp
        src/tool/resources.cpp
        test/tool/tool_test.cpp
        include/octopus/cli/ask.hpp
        include/octopus/cli/chat.hpp
        include/octopus/cli/cli.hpp
        include/octopus/cli/input_editor.hpp
        include/octopus/cli/terminal_input.hpp
        include/octopus/cli/terminal_renderer.hpp
        include/octopus/inference/backend/llama_cpp_backend.hpp
        include/octopus/llm/backend.hpp
        include/octopus/llm/completion.hpp
        include/octopus/llm/context.hpp
        include/octopus/llm/contracts.hpp
        include/octopus/llm/prompt.hpp
        include/octopus/llm/runtime.hpp
        include/octopus/llm/types.hpp
        src/cli/cli.cpp
        src/cli/input/input_editor.cpp
        src/cli/input/terminal_input.cpp
        src/cli/terminal/markdown.cpp
        src/cli/terminal/terminal_renderer.cpp
        src/cli/terminal/transcript.cpp
        src/cli/terminal/text.cpp
        src/cli/modes/ask.cpp
        src/cli/modes/chat.cpp
        src/inference/backend/llama_cpp_backend.cpp
        src/llm/completion.cpp
        src/llm/context.cpp
        src/llm/prompt.cpp
        src/llm/runtime.cpp
        src/models/alibaba/qwen3_5/integration.cpp
        src/models/alibaba/qwen3_5/integration.hpp
        apps/octo/main.cpp
        apps/octopusd/main.cpp
        include/octopus/cli/remote.hpp
        include/octopus/daemon/inference_worker.hpp
        include/octopus/daemon/service.hpp
        include/octopus/daemon/resume_monitor.hpp
        include/octopus/ipc/client.hpp
        include/octopus/ipc/protocol.hpp
        include/octopus/ipc/server.hpp
        src/cli/modes/remote.cpp
        src/daemon/inference_child.cpp
        src/daemon/inference_protocol.cpp
        src/daemon/inference_protocol.hpp
        src/daemon/inference_worker.cpp
        src/daemon/service.cpp
        src/daemon/resume_monitor.cpp
        src/ipc/client.cpp
        src/ipc/endpoint.cpp
        src/ipc/endpoint.hpp
        src/ipc/protocol.cpp
        src/ipc/server.cpp
        test/daemon/remote_fixture.cpp
        test/daemon/resume_monitor_test.cpp
        test/daemon/inference_worker_test.cpp
        test/ipc/protocol_test.cpp
        test/cli/ask_test.cpp
        test/cli/chat_test.cpp
        test/cli/cli_test.cpp
        test/cli/input_editor_test.cpp
        test/cli/terminal_input_test.cpp
        test/cli/terminal_renderer_test.cpp
        test/inference/completion_test.cpp
        test/integration/model_completion_probe.cpp
        test/integration/model_template_probe.cpp
        test/integration/probe_policy.hpp
        test/integration/tool_call_probe.cpp
        test/integration/web_search_probe.cpp
        test/integration/web_search_module_probe.cpp
        test/llm/runtime_test.cpp
        test/models/contracts/model_integration_contract.hpp
        test/models/alibaba/qwen3_5/integration_test.cpp
        test/smoke/public_header_compatibility_test.cpp
        test/smoke/smoke_test.cpp)

if(CLANG_FORMAT_EXE)
        add_custom_target(format-check
                COMMAND ${CLANG_FORMAT_EXE} --dry-run --Werror ${OCTOPUS_FORMAT_SOURCES}
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                COMMENT "Checking Octopus C++ formatting")
endif()

include(CTest)
include(cmake/ToolModules.cmake)
include(cmake/InferenceBackends.cmake)

# find Catch2 - if configured Conan2 will be used as dependency provider
if(BUILD_TESTING)
        find_package(Catch2 REQUIRED)
endif()
find_package(md4c REQUIRED CONFIG)
find_package(nlohmann_json REQUIRED CONFIG)
find_package(nlohmann_json_schema_validator REQUIRED CONFIG)
find_package(Threads REQUIRED)
find_package(CURL REQUIRED CONFIG)
find_package(libxml2 REQUIRED CONFIG)
include(FetchContent)
FetchContent_Declare(
        llama
        GIT_REPOSITORY https://github.com/ggml-org/llama.cpp.git
        GIT_TAG 834a243664114487f99520370a7a7b00fc7a486f
)
set(LLAMA_BUILD_COMMON ON CACHE BOOL
        "Build llama.cpp common utilities required by Octopus templates" FORCE)
FetchContent_MakeAvailable(llama)
if(NOT TARGET llama-common)
        message(FATAL_ERROR "Pinned llama.cpp did not provide llama-common")
endif()

add_library(octopus_cli STATIC src/cli/cli.cpp)
target_include_directories(octopus_cli PUBLIC include)
target_compile_features(octopus_cli PUBLIC cxx_std_17)
target_compile_options(octopus_cli PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_library(octopus_tool STATIC src/tool/schema.cpp src/tool/tool.cpp src/tool/security.cpp src/tool/manifest.cpp src/tool/resources.cpp src/tool/loader.cpp)
octopus_add_tool(octopus_tool_hello_world CATEGORY misc NAME hello_world
        SOURCES src/tool/misc/hello_world/main.cpp
        CONFORMANCE tests/tools/misc/hello_world/hello_world_test.cpp)
target_compile_definitions(octopus_tool PRIVATE OCTOPUS_MODULE_SUFFIX="${CMAKE_SHARED_MODULE_SUFFIX}")
target_link_libraries(octopus_tool PUBLIC ${CMAKE_DL_LIBS} PRIVATE nlohmann_json_schema_validator::validator)
target_include_directories(octopus_tool PUBLIC include)
target_compile_features(octopus_tool PUBLIC cxx_std_17)
target_link_libraries(octopus_tool PUBLIC nlohmann_json::nlohmann_json)
target_compile_options(octopus_tool PRIVATE -Wall -Wextra -Wpedantic -Werror)


add_library(octopus_infra_os STATIC src/infra/os/process_posix.cpp)
target_include_directories(octopus_infra_os PUBLIC include)
target_compile_features(octopus_infra_os PUBLIC cxx_std_17)
target_compile_options(octopus_infra_os PRIVATE -Wall -Wextra -Wpedantic -Werror)
set_target_properties(octopus_infra_os PROPERTIES POSITION_INDEPENDENT_CODE ON)
include(CheckCXXSymbolExists)
check_cxx_symbol_exists(posix_spawn_file_actions_addfchdir_np "spawn.h" OCTOPUS_HAS_SPAWN_FCHDIR)
check_cxx_symbol_exists(posix_spawn_file_actions_addclosefrom_np "spawn.h" OCTOPUS_HAS_SPAWN_CLOSEFROM)
if(OCTOPUS_HAS_SPAWN_FCHDIR AND OCTOPUS_HAS_SPAWN_CLOSEFROM)
        target_compile_definitions(octopus_infra_os PRIVATE OCTOPUS_HAS_SPAWN_CONTEXT=1)
endif()

octopus_add_tool(octopus_tool_os_exec CATEGORY os NAME exec
        SOURCES src/tool/os/exec/main.cpp
        CONFORMANCE tests/tools/os/exec/exec_test.cpp)
target_link_libraries(octopus_tool_os_exec PRIVATE octopus_infra_os)
add_library(octopus_infra_web STATIC
        src/infra/web/curl.cpp
        src/infra/web/url.cpp
        src/infra/web/http_date.cpp)
target_include_directories(octopus_infra_web PUBLIC include)
target_compile_features(octopus_infra_web PUBLIC cxx_std_17)
target_compile_options(octopus_infra_web PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(octopus_infra_web PRIVATE CURL::libcurl Threads::Threads)
set_target_properties(octopus_infra_web PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(octopus_web_search_domain STATIC
        src/tool/web/search/search.cpp
        src/tool/web/search/helpers/validators.cpp
        src/tool/web/search/helpers/normalizers.cpp
        src/tool/web/search/helpers/errors.cpp
        src/tool/web/search/helpers/responses.cpp
        src/tool/web/search/helpers/timestamps.cpp
)
target_link_libraries(octopus_web_search_domain PUBLIC octopus_tool)
target_compile_features(octopus_web_search_domain PUBLIC cxx_std_17)
target_compile_options(octopus_web_search_domain PRIVATE -Wall -Wextra -Wpedantic -Werror)
set_target_properties(octopus_web_search_domain PROPERTIES POSITION_INDEPENDENT_CODE ON)

octopus_add_tool(octopus_tool_web_search CATEGORY web NAME search
        SOURCES src/tool/web/search/main.cpp
                src/tool/web/search/engines/composition.cpp
                src/tool/web/search/engines/duckduckgo/duckduckgo.cpp
                src/tool/web/search/engines/tavily/tavily.cpp
        CONFORMANCE tests/tools/web/search/search_test.cpp)
target_link_libraries(octopus_tool_web_search PRIVATE octopus_web_search_domain octopus_infra_web LibXml2::LibXml2)
get_property(OCTOPUS_TOOL_TARGETS GLOBAL PROPERTY OCTOPUS_TOOL_TARGETS)

add_library(octopus_llm STATIC
        src/llm/completion.cpp
        src/llm/context.cpp
        src/llm/prompt.cpp
        src/llm/runtime.cpp)
target_include_directories(octopus_llm PUBLIC include)
target_link_libraries(octopus_llm PUBLIC octopus_tool)
target_compile_features(octopus_llm PUBLIC cxx_std_17)
target_compile_options(octopus_llm PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_library(octopus_chat STATIC
        src/chat/search_turn_policy.cpp
        src/chat/turn_finalization.cpp
        src/chat/turn_request.cpp
        src/chat/tool_batch.cpp
        src/chat/runtime.cpp
        src/chat/instructions/builtin.cpp
        src/chat/instructions/tools.cpp
        src/chat/instructions/turn.cpp)
target_include_directories(octopus_chat PUBLIC include)
target_compile_features(octopus_chat PUBLIC cxx_std_17)
target_link_libraries(octopus_chat PUBLIC octopus_llm octopus_tool)
target_compile_options(octopus_chat PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_library(octopus_ipc STATIC
        src/ipc/protocol.cpp
        src/ipc/endpoint.cpp
        src/ipc/client.cpp
        src/ipc/server.cpp)
target_include_directories(octopus_ipc PUBLIC include)
target_compile_features(octopus_ipc PUBLIC cxx_std_17)
target_link_libraries(octopus_ipc PUBLIC nlohmann_json::nlohmann_json PRIVATE Threads::Threads)
target_compile_options(octopus_ipc PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_library(octopus_cli_terminal STATIC
        src/cli/input/input_editor.cpp
        src/cli/input/terminal_input.cpp
        src/cli/terminal/markdown.cpp
        src/cli/terminal/terminal_renderer.cpp
        src/cli/terminal/tool_approval.cpp
        src/cli/terminal/transcript.cpp
        src/cli/terminal/text.cpp)
target_include_directories(octopus_cli_terminal PUBLIC include PRIVATE src)
target_compile_features(octopus_cli_terminal PUBLIC cxx_std_17)
target_link_libraries(octopus_cli_terminal PUBLIC octopus_cli nlohmann_json::nlohmann_json
        PRIVATE md4c::md4c Threads::Threads)
target_compile_options(octopus_cli_terminal PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_library(octopus_model_alibaba_qwen35 STATIC
        src/models/alibaba/qwen3_5/integration.cpp)
target_include_directories(octopus_model_alibaba_qwen35 PUBLIC include src)
target_compile_features(octopus_model_alibaba_qwen35 PUBLIC cxx_std_17)
target_link_libraries(octopus_model_alibaba_qwen35 PUBLIC octopus_llm)
target_compile_options(octopus_model_alibaba_qwen35 PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_library(octopus_inference_llama_cpp STATIC
        src/inference/backend/llama_cpp_backend.cpp)
target_include_directories(octopus_inference_llama_cpp PUBLIC include)
target_compile_features(octopus_inference_llama_cpp PUBLIC cxx_std_17)
target_link_libraries(octopus_inference_llama_cpp PUBLIC octopus_llm PRIVATE llama-common)
target_compile_options(octopus_inference_llama_cpp PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_library(octopus_inference_worker STATIC
        src/daemon/inference_worker.cpp
        src/daemon/inference_protocol.cpp)
target_include_directories(octopus_inference_worker PUBLIC include PRIVATE src)
target_compile_features(octopus_inference_worker PUBLIC cxx_std_17)
target_link_libraries(octopus_inference_worker PUBLIC nlohmann_json::nlohmann_json Threads::Threads)
target_compile_options(octopus_inference_worker PRIVATE -Wall -Wextra -Wpedantic -Werror)
if(OCTOPUS_HAS_SPAWN_CLOSEFROM)
        target_compile_definitions(octopus_inference_worker PRIVATE OCTOPUS_HAS_SPAWN_CLOSEFROM=1)
endif()

add_executable(octo apps/octo/main.cpp src/cli/modes/remote.cpp)
target_include_directories(octo PRIVATE src)
target_link_libraries(octo PRIVATE octopus_cli_terminal octopus_ipc)
target_compile_options(octo PRIVATE -Wall -Wextra -Wpedantic -Werror)
set_target_properties(octo PROPERTIES SKIP_BUILD_RPATH ON)

add_library(octopus_daemon_service STATIC src/daemon/service.cpp src/daemon/resume_monitor.cpp)
target_include_directories(octopus_daemon_service PUBLIC include PRIVATE src)
target_link_libraries(octopus_daemon_service PUBLIC octopus_ipc octopus_chat
        PRIVATE octopus_infra_os Threads::Threads)
target_compile_options(octopus_daemon_service PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(octopusd apps/octopusd/main.cpp src/daemon/inference_child.cpp)
add_dependencies(octopusd ${OCTOPUS_TOOL_TARGETS})
target_include_directories(octopusd PRIVATE src)
target_link_libraries(octopusd PRIVATE
        octopus_daemon_service
        octopus_model_alibaba_qwen35
        octopus_inference_llama_cpp
        octopus_inference_worker)
target_compile_options(octopusd PRIVATE -Wall -Wextra -Wpedantic -Werror)

include(GNUInstallDirs)
install(TARGETS octo octopusd RUNTIME DESTINATION bin)

# The bundled shared inference libraries are installed by llama.cpp.
# Keep both direct and transitive lookups relative to the installed files.
if(APPLE)
        set(octopus_install_origin "@loader_path")
else()
        set(octopus_install_origin "$ORIGIN")
endif()
file(RELATIVE_PATH octopus_install_libdir "${CMAKE_INSTALL_PREFIX}/bin" "${CMAKE_INSTALL_FULL_LIBDIR}")
set_property(TARGET octopusd APPEND PROPERTY INSTALL_RPATH
        "${octopus_install_origin}/${octopus_install_libdir}")
foreach(library llama-common llama ggml ggml-base ggml-cpu ggml-vulkan)
        if(TARGET ${library})
                set_property(TARGET ${library} APPEND PROPERTY INSTALL_RPATH
                        "${octopus_install_origin}")
        endif()
endforeach()

if(BUILD_TESTING)
        add_library(octopus_cli_modes STATIC src/cli/modes/ask.cpp src/cli/modes/chat.cpp)
        target_include_directories(octopus_cli_modes PRIVATE src)
        target_link_libraries(octopus_cli_modes PUBLIC octopus_cli_terminal octopus_chat)
        target_compile_options(octopus_cli_modes PRIVATE -Wall -Wextra -Wpedantic -Werror)

        add_test(NAME tool-module-registration
                COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/test/cmake/tool_modules_test.cmake)
        add_test(NAME inference-backend-policy
                COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/test/cmake/inference_backends_test.cmake)
endif()

if(Catch2_FOUND AND BUILD_TESTING)
        add_subdirectory(test)
endif()
