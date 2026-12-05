# The Python bridge is a separate DLL and must resolve the native decoder
# through the import library. Inspecting it does not execute target code.
if(NOT NM OR NOT IMPORT_LIBRARY OR NOT EXISTS "${IMPORT_LIBRARY}")
    message(FATAL_ERROR "A cross nm tool and native canvas import library are required")
endif()
execute_process(COMMAND "${NM}" -g -C "${IMPORT_LIBRARY}"
    RESULT_VARIABLE status OUTPUT_VARIABLE symbols ERROR_VARIABLE error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "Cannot inspect the shared canvas import library: ${error}")
endif()
string(FIND "${symbols}" "iiSharedCanvas::detail::decodeTimelineProject(" position)
if(position EQUAL -1)
    message(FATAL_ERROR "The sequence decoder needed by the Python bridge is missing from the import library")
endif()
