# Give Ninja one preprocessor edge per source and let GCC track included headers.
set(_helper "${CMAKE_CURRENT_LIST_DIR}/qstr.py")
set(_parts "")
set(_sources ${MICROPY_SOURCE_QSTR})
list(REMOVE_DUPLICATES _sources)
foreach(_src IN LISTS _sources)
    if(NOT _src MATCHES "\\.(c|cpp|cc|cxx|C)$")
        continue()
    endif()
    string(MD5 _key "${_src}")
    set(_part "${MICROPY_GENHDR_DIR}/${_key}.i")
    add_custom_command(
        OUTPUT "${_part}"
        COMMAND ${CMAKE_C_COMPILER} -E ${MICROPY_CPP_FLAGS} -DNO_QSTR
            -MD -MF "${_part}.d" -MT "${_part}" "${_src}" -o "${_part}"
        DEPENDS "${_src}" ${MICROPY_MPVERSION}
        DEPFILE "${_part}.d"
        VERBATIM COMMAND_EXPAND_LISTS)
    list(APPEND _parts "${_part}")
endforeach()
set(_args "${CMAKE_BINARY_DIR}/spfm-qstr.args")
file(GENERATE OUTPUT "${_args}"
    CONTENT "$<JOIN:${MICROPY_CPP_FLAGS},\n>\n--sources\n$<JOIN:${_parts},\n>\n")
add_custom_command(
    OUTPUT ${MICROPY_QSTRDEFS_LAST}
    COMMAND ${Python3_EXECUTABLE} "${_helper}" join ${CMAKE_C_COMPILER} ${MICROPY_QSTRDEFS_LAST}
    DEPENDS ${_parts} "${_args}" "${_helper}"
    VERBATIM)
