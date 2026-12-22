# Lets OpenSpeak crash on purpose, in the ways that matter, and checks that it left a report
# and its log behind. Run by ctest on Windows with -DPROGRAM=<openspeak.exe> -DFOLDER=<empty folder>.

foreach(how access abort)
    file(REMOVE_RECURSE "${FOLDER}")
    set(ENV{OPENSPEAK_LOG_DIR} "${FOLDER}")
    execute_process(COMMAND "${PROGRAM}" --test-crash ${how}
        RESULT_VARIABLE result TIMEOUT 60 OUTPUT_QUIET ERROR_QUIET)
    if(result EQUAL 0 OR result MATCHES "timeout")
        message(FATAL_ERROR "${how}: OpenSpeak did not crash as it should: ${result}")
    endif()

    file(GLOB reports "${FOLDER}/crash-*.dmp")
    list(LENGTH reports count)
    if(NOT count EQUAL 1)
        message(FATAL_ERROR "${how}: ${count} crash reports instead of one")
    endif()
    file(SIZE "${reports}" size)
    if(size LESS 10000)
        message(FATAL_ERROR "${how}: the crash report has only ${size} bytes")
    endif()

    # What was on the stack is private, see crashOnPurpose().
    file(READ "${reports}" content HEX)
    string(FIND "${content}" "a5a2abb0b986" place)
    if(NOT place EQUAL -1)
        message(FATAL_ERROR "${how}: the crash report holds a secret from the stack")
    endif()

    file(READ "${FOLDER}/openspeak.log" log)
    if(NOT log MATCHES "started on" OR NOT log MATCHES "crashing on purpose: ${how}")
        message(FATAL_ERROR "${how}: the log lacks what happened before:\n${log}")
    endif()
    message(STATUS "${how}: report of ${size} bytes, exit code ${result}")
endforeach()
file(REMOVE_RECURSE "${FOLDER}")
