string(RANDOM LENGTH 12 suffix)
set(scratch "${BUILD_DIR}/installed-octo-${suffix}")
set(prefix "${scratch}/prefix")
file(MAKE_DIRECTORY "${scratch}/work")
file(WRITE "${scratch}/empty" "")

function(check_install)
    execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config "${CONFIG}"
                            --prefix "${prefix}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE diagnostics)
    if(NOT status STREQUAL "0")
        message(FATAL_ERROR "Install failed with status ${status}\n${output}\n${diagnostics}")
    endif()

    foreach(tool misc/hello_world os/exec web/search)
        set(resource "${prefix}/share/octopus/tools/${tool}")
        if(NOT EXISTS "${resource}/manifest.json" OR NOT EXISTS "${resource}/tool${MODULE_SUFFIX}")
            message(FATAL_ERROR "Missing installed tool ${tool}")
        endif()
    endforeach()

    set(octo "${prefix}/bin/octo")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env --unset=LD_LIBRARY_PATH
                            --unset=DYLD_LIBRARY_PATH "${octo}" --help
                    WORKING_DIRECTORY "${scratch}/work" TIMEOUT 10
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE diagnostics)
    if(NOT status STREQUAL "0" OR NOT output MATCHES "Usage|usage")
        message(FATAL_ERROR "Installed help failed with status ${status}\n${output}\n${diagnostics}")
    endif()

    execute_process(COMMAND "${CMAKE_COMMAND}" -E env --unset=LD_LIBRARY_PATH
                            --unset=DYLD_LIBRARY_PATH "${octo}"
                    WORKING_DIRECTORY "${scratch}/work" INPUT_FILE "${scratch}/empty" TIMEOUT 10
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE diagnostics)
    if(NOT status STREQUAL "0")
        message(FATAL_ERROR "Installed chat failed with status ${status}\n${output}\n${diagnostics}")
    endif()
endfunction()

check_install()
file(REMOVE_RECURSE "${scratch}")
