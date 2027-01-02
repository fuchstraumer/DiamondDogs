# Per-module SchemaHash lockfile verification (POST_BUILD + CTest).
# Catches accidental reflected-schema drift at build time without hand-typed C++ hash literals.

function(dd_add_schema_lock_check TARGET_NAME)
    cmake_parse_arguments(ARG "" "FILTER;LOCKFILE" "" ${ARGN})
    if(EMSCRIPTEN)
        return()
    endif()

    if(NOT ARG_FILTER)
        set(ARG_FILTER "SchemaLock.DumpSchemas")
    endif()

    if(NOT ARG_LOCKFILE)
        message(FATAL_ERROR "dd_add_schema_lock_check(${TARGET_NAME}) requires LOCKFILE.")
    endif()

    if(NOT TARGET Python3::Interpreter)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
    endif()

    set(_script "${PROJECT_SOURCE_DIR}/scripts/dev/check_schema_lock.py")

    add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
        COMMAND Python3::Interpreter
            "${_script}"
            --exe "$<TARGET_FILE:${TARGET_NAME}>"
            --filter "${ARG_FILTER}"
            --lockfile "${ARG_LOCKFILE}"
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:${TARGET_NAME}>"
        COMMENT "Verifying SchemaHash lockfile ${ARG_LOCKFILE}"
        VERBATIM
    )

    add_test(
        NAME "${TARGET_NAME}.SchemaLockCheck"
        COMMAND Python3::Interpreter
            "${_script}"
            --exe "$<TARGET_FILE:${TARGET_NAME}>"
            --filter "${ARG_FILTER}"
            --lockfile "${ARG_LOCKFILE}"
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:${TARGET_NAME}>"
    )
endfunction()
