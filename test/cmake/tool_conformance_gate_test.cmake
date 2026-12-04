if(NOT EXISTS "${TOOL_TEST_EXECUTABLE}")
    message(FATAL_ERROR "Missing tool test executable")
endif()
execute_process(COMMAND "${TOOL_TEST_EXECUTABLE}" "[tool-conformance][unregistered.fixture]"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(result EQUAL 0 OR NOT "${output}${error}" MATCHES "No test cases matched")
    message(FATAL_ERROR "A tool without matching conformance cases must fail: ${output}${error}")
endif()
