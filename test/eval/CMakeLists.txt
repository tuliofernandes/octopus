set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/..")

add_executable(octopus_chat_fixture_tests fixture_test.cpp)
target_link_libraries(octopus_chat_fixture_tests PRIVATE octopus_chat Catch2::Catch2WithMain)
target_compile_features(octopus_chat_fixture_tests PRIVATE cxx_std_17)
target_compile_options(octopus_chat_fixture_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
configure_file(fixtures-v1.json fixtures-v1.json COPYONLY)
target_compile_definitions(octopus_chat_fixture_tests PRIVATE
        OCTOPUS_EVAL_TOOL_ROOT="${CMAKE_BINARY_DIR}/share/octopus/tools"
        OCTOPUS_CHAT_FIXTURES="${CMAKE_CURRENT_BINARY_DIR}/fixtures-v1.json")
catch_discover_tests(octopus_chat_fixture_tests PROPERTIES TIMEOUT 20)

# Opt-in GGUF evaluation with the same versioned input as the scripted fixtures.
add_executable(octopus_gguf_baseline EXCLUDE_FROM_ALL gguf_baseline.cpp)
target_link_libraries(octopus_gguf_baseline PRIVATE
        octopus_cli_modes octopus_model_alibaba_qwen35 octopus_inference_llama_cpp)
target_compile_features(octopus_gguf_baseline PRIVATE cxx_std_17)
target_compile_options(octopus_gguf_baseline PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_compile_definitions(octopus_gguf_baseline PRIVATE
        OCTOPUS_EVAL_TOOL_ROOT="${CMAKE_BINARY_DIR}/share/octopus/tools"
        OCTOPUS_CHAT_FIXTURES="${CMAKE_CURRENT_BINARY_DIR}/fixtures-v1.json"
        OCTOPUS_EVAL_RESULTS_DIR="${CMAKE_BINARY_DIR}/eval-results")
