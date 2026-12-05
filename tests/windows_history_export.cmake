# Inspect the Windows import library without executing any target code. History
# callers must be able to format an error returned across the DLL boundary.
if(NOT NM OR NOT IMPORT_LIBRARY OR NOT EXISTS "${IMPORT_LIBRARY}")
    message(FATAL_ERROR "A cross nm tool and shared canvas import library are required")
endif()
execute_process(COMMAND "${NM}" -g -C "${IMPORT_LIBRARY}"
    RESULT_VARIABLE status OUTPUT_VARIABLE symbols ERROR_VARIABLE error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "Cannot inspect shared canvas exports: ${error}")
endif()
string(FIND "${symbols}" "iiSharedCanvas::DocumentHistoryResult::message() const" position)
if(position EQUAL -1)
    message(FATAL_ERROR "The document history error message is missing from the import library")
endif()
