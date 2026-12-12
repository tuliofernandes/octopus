string(RANDOM LENGTH 12 suffix)
set(results "${CMAKE_CURRENT_BINARY_DIR}/gguf-unavailable-${suffix}")
file(MAKE_DIRECTORY "${results}")

foreach(case missing invalid)
    set(model "${results}/${case}.gguf")
    set(csv "${results}/${case}.csv")
    set(previous "case,result\nOVERALL,100/100\n")
    file(WRITE "${csv}" "${previous}")
    if(case STREQUAL "invalid")
        file(WRITE "${model}" "invalid GGUF")
    endif()

    execute_process(COMMAND "${RUNNER}" "${model}" "${results}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE events ERROR_VARIABLE diagnostics)
    file(READ "${csv}" actual)
    if(NOT status STREQUAL "2" OR NOT events MATCHES "\"event\":\"runner_error\"" OR
       events MATCHES "\"event\":\"backend_initialized\"|\"event\":\"run_end\"" OR
       NOT actual STREQUAL previous)
        message(FATAL_ERROR "${case}: status=${status}\n${events}\n${diagnostics}\nCSV:\n${actual}")
    endif()
endforeach()

file(REMOVE_RECURSE "${results}")
