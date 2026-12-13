# Optional host-side Python bridge. Native applications, including iPad apps,
# do not link this shared library or a Python interpreter.
add_library(iiSharedCanvasPython SHARED ProjectedStrokeBridge.cpp ProjectedStrokeBridge.h CanvasControlBridge.cpp CanvasControlBridge.h SequenceBridge_p.hpp SequenceModelBridge_p.hpp SequenceModelTypes_p.hpp)
target_compile_features(iiSharedCanvasPython PRIVATE cxx_std_23)
target_compile_definitions(iiSharedCanvasPython PRIVATE IISC_PYTHON_BUILD=1)
target_link_libraries(iiSharedCanvasPython PRIVATE iiSharedCanvas::Native)
if(WIN32 AND BUILD_TESTING)
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/python-runtime-dirs-$<CONFIG>.txt"
        CONTENT "$<JOIN:$<TARGET_RUNTIME_DLL_DIRS:iiSharedCanvasPython>,\n>\n")
    set(_iisc_python_runner "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/WindowsPythonRunner.py"
        "${CMAKE_CURRENT_BINARY_DIR}/python-runtime-dirs-$<CONFIG>.txt")
endif()
if(TARGET iiSharedCanvasGui)
    # Keep GUI/Vulkan dependencies out of the existing headless Python bridge.
    add_library(iiSharedCanvasGuiPython SHARED CanvasGuiBridge.cpp CanvasGuiBridge.h)
    target_compile_features(iiSharedCanvasGuiPython PRIVATE cxx_std_23)
    target_compile_definitions(iiSharedCanvasGuiPython PRIVATE IISC_PYTHON_BUILD=1)
    target_link_libraries(iiSharedCanvasGuiPython PRIVATE iiSharedCanvas::Gui)
    if(WIN32 AND BUILD_TESTING)
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gui-python-runtime-dirs-$<CONFIG>.txt"
            CONTENT "$<JOIN:$<TARGET_RUNTIME_DLL_DIRS:iiSharedCanvasGuiPython>,\n>\n")
        set(_iisc_gui_python_runner "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/WindowsPythonRunner.py"
            "${CMAKE_CURRENT_BINARY_DIR}/gui-python-runtime-dirs-$<CONFIG>.txt")
    endif()
    set_target_properties(iiSharedCanvasGuiPython PROPERTIES CXX_EXTENSIONS OFF)
    if(APPLE)
        set_target_properties(iiSharedCanvasGuiPython PROPERTIES INSTALL_RPATH
            "@loader_path;@loader_path/../../iiPaintEngine/lib;@loader_path/../../iiFileProvider/lib;@loader_path/../../iiSDKCore/lib;@loader_path/../../iiImageCodec/lib;@loader_path/../../Vulkan/lib")
    elseif(UNIX)
        set_target_properties(iiSharedCanvasGuiPython PROPERTIES INSTALL_RPATH
            "$ORIGIN;$ORIGIN/../../iiPaintEngine/lib;$ORIGIN/../../iiFileProvider/lib;$ORIGIN/../../iiSDKCore/lib;$ORIGIN/../../iiImageCodec/lib;$ORIGIN/../../Vulkan/lib")
    endif()
    install(TARGETS iiSharedCanvasGuiPython LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    install(FILES CanvasGuiBridge.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/iiSharedCanvas/Python)
endif()
set_target_properties(iiSharedCanvasPython PROPERTIES CXX_EXTENSIONS OFF)
if(APPLE)
    set_target_properties(iiSharedCanvasPython PROPERTIES INSTALL_RPATH
        "@loader_path;@loader_path/../../iiPaintEngine/lib;@loader_path/../../iiFileProvider/lib;@loader_path/../../iiSDKCore/lib;@loader_path/../../iiImageCodec/lib")
elseif(UNIX)
    set_target_properties(iiSharedCanvasPython PROPERTIES INSTALL_RPATH
        "$ORIGIN;$ORIGIN/../../iiPaintEngine/lib;$ORIGIN/../../iiFileProvider/lib;$ORIGIN/../../iiSDKCore/lib;$ORIGIN/../../iiImageCodec/lib")
endif()
install(TARGETS iiSharedCanvasPython
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES iisharedcanvas.py DESTINATION ${CMAKE_INSTALL_DATADIR}/iiSharedCanvasNative/python)
install(FILES ProjectedStrokeBridge.h CanvasControlBridge.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/iiSharedCanvas/Python)

if(BUILD_TESTING)
    find_package(Python3 3.9 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME iiSharedCanvas.Native.PsdCompatibilityPython
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/PsdCompatibilityPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.PsdCompatibilityPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_executable(iiSharedCanvasNativeVideoSourceFrameFixture ../../tests/VideoSourceFrameFixture.cpp)
        target_link_libraries(iiSharedCanvasNativeVideoSourceFrameFixture PRIVATE iiSharedCanvas::Native)
        add_test(NAME iiSharedCanvas.Native.VideoSourceFramePython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/VideoSourceFramePythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}"
                    "$<TARGET_FILE:iiSharedCanvasNativeVideoSourceFrameFixture>")
        set_tests_properties(iiSharedCanvas.Native.VideoSourceFramePython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        if(TARGET iiSharedCanvasGui)
            add_test(NAME iiSharedCanvas.Native.CanvasGuiPython
                COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_gui_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/CanvasGuiPythonTest.py"
                        "$<TARGET_FILE:iiSharedCanvasGuiPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
            set_tests_properties(iiSharedCanvas.Native.CanvasGuiPython PROPERTIES TIMEOUT 120
                ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        endif()
        add_test(NAME iiSharedCanvas.Native.SequenceOperationsPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/SequenceOperationsPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}"
                    "$<TARGET_FILE:iiSharedCanvasNativeSequenceOperationsTest>" "${_iisc_test_work}/sequence-python"
                    "$<TARGET_FILE:iiSharedCanvasNativeSequencePersistenceRichTest>")
        set_tests_properties(iiSharedCanvas.Native.SequenceOperationsPython PROPERTIES TIMEOUT 300
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.NestedSequenceFramePython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/NestedSequenceFramePythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}"
                    "$<TARGET_FILE:iiSharedCanvasNativeTimelineNestedFrameMatchingTest>" "${_iisc_test_work}/nested-frame-python"
                    "$<TARGET_FILE:iiSharedCanvasNativeSequenceOperationsTest>")
        set_tests_properties(iiSharedCanvas.Native.NestedSequenceFramePython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.ChannelExchangePython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/ChannelExchangePythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.ChannelExchangePython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.CanvasOperationsPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/CanvasOperationsPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.CanvasOperationsPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.LayerEditingPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/LayerEditingPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.LayerEditingPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.LayerReversePython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/LayerReversePythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.LayerReversePython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.TextLayerPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/TextLayerPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.TextLayerPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.LayerContentOperationsPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/LayerContentOperationsPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.LayerContentOperationsPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.SelectionLayerRelationsPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/SelectionLayerRelationsPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.SelectionLayerRelationsPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.LayerBasedSlicePython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/LayerBasedSlicePythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.LayerBasedSlicePython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.LayerSliceLayoutPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/LayerSliceLayoutPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.LayerSliceLayoutPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.LayerGroupMaskPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/LayerGroupMaskPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.LayerGroupMaskPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.GroupVectorMaskPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/GroupVectorMaskPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.GroupVectorMaskPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.NativeColorPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/NativeColorPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.NativeColorPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.DocumentCountPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/DocumentCountPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.DocumentCountPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.DocumentNotesPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/DocumentNotesPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.DocumentNotesPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.DocumentAssetControlPython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/DocumentAssetControlPythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.DocumentAssetControlPython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
        add_test(NAME iiSharedCanvas.Native.ProjectedStrokePython
            COMMAND "${Python3_EXECUTABLE}" -B ${_iisc_python_runner} "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/ProjectedStrokePythonTest.py"
                    "$<TARGET_FILE:iiSharedCanvasPython>" "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(iiSharedCanvas.Native.ProjectedStrokePython PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "DYLD_LIBRARY_PATH=unset:;DYLD_FALLBACK_LIBRARY_PATH=unset:;DYLD_FRAMEWORK_PATH=unset:;LD_LIBRARY_PATH=unset:")
    endif()
endif()
