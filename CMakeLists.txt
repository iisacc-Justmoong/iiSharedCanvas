cmake_minimum_required(VERSION 3.31)
project(iiSharedCanvas VERSION 0.53.1 LANGUAGES CXX)
include(./cmake/ModuleImports.cmake)
# File creation is owned by iiFileProvider.



set(IISHAREDCANVAS_LICENSE_SPDX "MIT")

if(PROJECT_IS_TOP_LEVEL AND CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(_sdk_home "$ENV{HOME}")
    if(_sdk_home STREQUAL "")
        set(_sdk_home "$ENV{USERPROFILE}")
    endif()
    set(CMAKE_INSTALL_PREFIX "${_sdk_home}/.local/SDK/iiSharedCanvas"
        CACHE PATH "SDK installation prefix" FORCE)
    unset(_sdk_home)
endif()

include(CTest)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(GenerateExportHeader)
option(IISHAREDCANVAS_BUILD_QT_API "Build the legacy Qt media/Quick package" ON)
option(IISHAREDCANVAS_BUILD_SHARED "Build iiSharedCanvas as a shared library." ON)
option(IISHAREDCANVAS_BUILD_PYTHON_API "Build the optional host Python raster API." ON)
if(EMSCRIPTEN AND IISHAREDCANVAS_BUILD_SHARED)
    set_property(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS TRUE)
endif()
# Resolve linked source resources and exclude private test work from packages.
file(REAL_PATH "${CMAKE_CURRENT_SOURCE_DIR}/resources" _iisc_resource_source)
include(cmake/iiSharedCanvasInstallResources.cmake)
iisc_install_resources("${_iisc_resource_source}" "${CMAKE_INSTALL_DATADIR}/iiSharedCanvas/resources")
if(BUILD_TESTING)
    include(cmake/iiSharedCanvasTestWorkDir.cmake)
    iisc_configure_test_work_dir(_iisc_test_work "${_iisc_resource_source}")
    add_test(NAME iiSharedCanvas.TestWorkDirContract COMMAND "${CMAKE_COMMAND}"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}" "-DWORK_DIR=${_iisc_test_work}" "-DBUILD_ROOT=${CMAKE_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/NativeTestWorkDirContract.cmake")
    set_tests_properties(iiSharedCanvas.TestWorkDirContract PROPERTIES TIMEOUT 60)
    add_test(NAME iiSharedCanvas.ResourcesInstall COMMAND "${CMAKE_COMMAND}"
        "-DSDK_BUILD=${CMAKE_BINARY_DIR}" "-DRESOURCE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/resources"
        "-DINSTALL_DATADIR=${CMAKE_INSTALL_DATADIR}" "-DOUTPUT_ROOT=${_iisc_test_work}"
        "-DCONFIGURATION=$<CONFIG>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/NativeResourceInstall.cmake")
    set_tests_properties(iiSharedCanvas.ResourcesInstall PROPERTIES TIMEOUT 900
        SKIP_REGULAR_EXPRESSION "SKIP: Resource install test requires a relative install data directory")
endif()
if(NOT IISHAREDCANVAS_BUILD_QT_API)
    include(cmake/iiSharedCanvasNative.cmake)
    return()
endif()

if(BUILD_TESTING)
    add_executable(iiSharedCanvasDocumentCommitTest tests/DocumentCommitTest.cpp)
    target_link_libraries(iiSharedCanvasDocumentCommitTest PRIVATE iiSharedCanvas::Core)
    add_test(NAME iiSharedCanvas.DocumentCommit COMMAND iiSharedCanvasDocumentCommitTest)
    add_executable(iiSharedCanvasPublicationMetadataTest tests/PublicationMetadataTest.cpp)
    target_link_libraries(iiSharedCanvasPublicationMetadataTest PRIVATE iiSharedCanvas::Core iiFileProvider::Native ZLIB::ZLIB)
    target_compile_definitions(iiSharedCanvasPublicationMetadataTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.PublicationMetadata COMMAND iiSharedCanvasPublicationMetadataTest)
    add_executable(iiSharedCanvasDocumentSnapshotTest tests/DocumentSnapshotTest.cpp)
    target_link_libraries(iiSharedCanvasDocumentSnapshotTest PRIVATE iiSharedCanvas::iiSharedCanvas SQLite3::SQLite3)
    target_compile_definitions(iiSharedCanvasDocumentSnapshotTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.DocumentSnapshot COMMAND iiSharedCanvasDocumentSnapshotTest)
    add_executable(iiSharedCanvasDocumentPreviewTest tests/DocumentPreviewTest.cpp)
    target_link_libraries(iiSharedCanvasDocumentPreviewTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasDocumentPreviewTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.DocumentPreview COMMAND iiSharedCanvasDocumentPreviewTest)
    set_tests_properties(iiSharedCanvas.DocumentPreview PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(iiSharedCanvasFourLayerTypeTest tests/FourLayerTypeTest.cpp)
    target_link_libraries(iiSharedCanvasFourLayerTypeTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasFourLayerTypeTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
    add_test(NAME iiSharedCanvas.FourLayerType COMMAND iiSharedCanvasFourLayerTypeTest)
    add_executable(iiSharedCanvasDynamicFrameContentTest tests/DynamicFrameContentTest.cpp)
    target_link_libraries(iiSharedCanvasDynamicFrameContentTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasDynamicFrameContentTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
    add_test(NAME iiSharedCanvas.DynamicFrameContent COMMAND iiSharedCanvasDynamicFrameContentTest)
    add_executable(iiSharedCanvasArtboardTest tests/ArtboardTest.cpp)
    target_link_libraries(iiSharedCanvasArtboardTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasArtboardTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
    add_test(NAME iiSharedCanvas.Artboard COMMAND iiSharedCanvasArtboardTest)
    add_executable(iiSharedCanvasArtboardRegionTest tests/ArtboardRegionTest.cpp)
    target_link_libraries(iiSharedCanvasArtboardRegionTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.ArtboardRegion COMMAND iiSharedCanvasArtboardRegionTest)
    add_executable(iiSharedCanvasMlsdTest tests/MlsdTest.cpp)
    target_link_libraries(iiSharedCanvasMlsdTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasMlsdTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.Mlsd COMMAND iiSharedCanvasMlsdTest)
    add_executable(iiSharedCanvasCannyTest tests/CannyTest.cpp)
    target_link_libraries(iiSharedCanvasCannyTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasCannyTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.Canny COMMAND iiSharedCanvasCannyTest)
    add_executable(iiSharedCanvasScribbleTest tests/ScribbleTest.cpp)
    target_link_libraries(iiSharedCanvasScribbleTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasScribbleTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.Scribble COMMAND iiSharedCanvasScribbleTest)
    add_executable(iiSharedCanvasLineArtTest tests/LineArtTest.cpp)
    target_link_libraries(iiSharedCanvasLineArtTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasLineArtTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.LineArt COMMAND iiSharedCanvasLineArtTest)
    add_executable(iiSharedCanvasNormalMapTest tests/NormalMapTest.cpp)
    target_link_libraries(iiSharedCanvasNormalMapTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasNormalMapTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.NormalMap COMMAND iiSharedCanvasNormalMapTest)
    add_executable(iiSharedCanvasShuffleTest tests/ShuffleTest.cpp)
    target_link_libraries(iiSharedCanvasShuffleTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasShuffleTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.Shuffle COMMAND iiSharedCanvasShuffleTest)
    add_executable(iiSharedCanvasTileTest tests/TileTest.cpp)
    target_link_libraries(iiSharedCanvasTileTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasTileTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.Tile COMMAND iiSharedCanvasTileTest)
    add_executable(iiSharedCanvasReferenceTest tests/ReferenceTest.cpp)
    target_link_libraries(iiSharedCanvasReferenceTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasReferenceTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.Reference COMMAND iiSharedCanvasReferenceTest)
    add_executable(iiSharedCanvasControlNetParametersTest tests/ControlNetParametersTest.cpp)
    target_link_libraries(iiSharedCanvasControlNetParametersTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasControlNetParametersTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.ControlNetParameters COMMAND iiSharedCanvasControlNetParametersTest)
    add_executable(iiSharedCanvasIpAdapterTest tests/IpAdapterTest.cpp)
    target_link_libraries(iiSharedCanvasIpAdapterTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasIpAdapterTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.IpAdapter COMMAND iiSharedCanvasIpAdapterTest)
    add_executable(iiSharedCanvasDepthTest tests/DepthTest.cpp)
    target_link_libraries(iiSharedCanvasDepthTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasDepthTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.Depth COMMAND iiSharedCanvasDepthTest)
    add_executable(iiSharedCanvasPoseTest tests/PoseTest.cpp)
    target_link_libraries(iiSharedCanvasPoseTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasPoseTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.Pose COMMAND iiSharedCanvasPoseTest)
    add_executable(iiSharedCanvasSemanticSegmentTest tests/SemanticSegmentTest.cpp)
    target_link_libraries(iiSharedCanvasSemanticSegmentTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasSemanticSegmentTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.SemanticSegment COMMAND iiSharedCanvasSemanticSegmentTest)
    add_executable(iiSharedCanvasLayerKindTest tests/LayerKindTest.cpp)
    target_link_libraries(iiSharedCanvasLayerKindTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasLayerKindTest PRIVATE
        IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.LayerKind COMMAND iiSharedCanvasLayerKindTest)
    add_executable(iiSharedCanvasCanvasMediaTest tests/CanvasMediaTest.cpp)
    target_link_libraries(iiSharedCanvasCanvasMediaTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.CanvasMedia COMMAND iiSharedCanvasCanvasMediaTest)
    add_executable(iiSharedCanvasVideoSourceFramePlanTest tests/VideoSourceFramePlanTest.cpp)
    target_link_libraries(iiSharedCanvasVideoSourceFramePlanTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.VideoSourceFramePlan COMMAND iiSharedCanvasVideoSourceFramePlanTest)
    add_executable(iiSharedCanvasCanvasMediaPersistenceTest tests/CanvasMediaPersistenceTest.cpp)
    target_link_libraries(iiSharedCanvasCanvasMediaPersistenceTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasCanvasMediaPersistenceTest PRIVATE
        IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
    add_test(NAME iiSharedCanvas.CanvasMediaPersistence COMMAND iiSharedCanvasCanvasMediaPersistenceTest)
endif()

if(EXISTS "$ENV{HOME}/.local/SDK/iiPaintEngine")
    list(PREPEND CMAKE_PREFIX_PATH "$ENV{HOME}/.local/SDK/iiPaintEngine")
endif()

list(PREPEND CMAKE_PREFIX_PATH "$ENV{HOME}/.local/SDK/iiFileProvider")
find_package(iiPaintEngine 0.5.4 CONFIG REQUIRED)
find_package(iiSDKCore 0.18 CONFIG REQUIRED COMPONENTS Contracts)
find_package(iiFileProvider 0.7.3 CONFIG REQUIRED HINTS "$ENV{IIFILEPROVIDER_PREFIX}" "$ENV{HOME}/.local/SDK/iiFileProvider")
find_package(iiFileProviderNative 0.8.3 CONFIG REQUIRED)
option(IISHAREDCANVAS_BUILD_QUICK "Build Qt Quick presentation adapters" ON)
find_package(Qt6 6.8.3 EXACT REQUIRED COMPONENTS Core Gui)
if(IISHAREDCANVAS_BUILD_QUICK)
    find_package(Qt6 6.8.3 EXACT REQUIRED COMPONENTS Qml Quick)
endif()
find_package(ZLIB 1.2.9 REQUIRED)
find_package(libzip 1.7.3 CONFIG REQUIRED)
set(IISHAREDCANVAS_TEST_PACKAGE_PREFIX "" CACHE PATH
    "Existing staged installation for the Core runtime-path consumer check")
if(BUILD_TESTING AND APPLE AND IISHAREDCANVAS_TEST_PACKAGE_PREFIX)
    add_test(NAME iiSharedCanvas.InstalledCoreRuntimePath COMMAND "${CMAKE_COMMAND}"
        -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/core_runtime_path"
        -B "${CMAKE_CURRENT_BINARY_DIR}/tests/core-runtime-path"
        "-DCANVAS_PREFIX=${IISHAREDCANVAS_TEST_PACKAGE_PREFIX}"
        "-DiiSharedCanvas_DIR=${IISHAREDCANVAS_TEST_PACKAGE_PREFIX}/${CMAKE_INSTALL_LIBDIR}/cmake/iiSharedCanvas"
        "-DCMAKE_PREFIX_PATH=${CMAKE_PREFIX_PATH}" "-DQt6_DIR=${Qt6_DIR}"
        "-DiiFileProvider_DIR=${iiFileProvider_DIR}"
        "-DiiFileProviderNative_DIR=${iiFileProviderNative_DIR}"
        "-Dlibzip_DIR=${libzip_DIR}")
endif()
if(BUILD_TESTING)
    block(SCOPE_FOR VARIABLES)
        # Prefer the SDK/library headers over SQLite copies embedded in unrelated frameworks.
        set(CMAKE_FIND_FRAMEWORK LAST)
        find_package(SQLite3 3.26 REQUIRED)
    endblock()
    if(NOT TARGET SQLite3::SQLite3)
        add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
    endif()
endif()

include(cmake/iiSharedCanvasAppleQtCompatibility.cmake)

set(IISHAREDCANVAS_LIBRARY_TYPE STATIC)
if(IISHAREDCANVAS_BUILD_SHARED)
    set(IISHAREDCANVAS_LIBRARY_TYPE SHARED)
endif()

add_library(iiSharedCanvasCore ${IISHAREDCANVAS_LIBRARY_TYPE}
        src/Render/DocumentPreview.cpp
        src/Render/DocumentPreview.h
        src/Audio/AudioCodec.cpp
        src/Audio/AudioCodec.h
        src/Bitmap/BitmapCodec.cpp
        src/Bitmap/BitmapCodec.h
        src/Bitmap/ExtendedBitmapCodec.cpp
        src/Bitmap/ExtendedBitmapCodec_p.hpp
        src/Bitmap/BitmapEditor.cpp
        src/Bitmap/BitmapEditJournal_p.cpp
        src/Bitmap/BitmapEditor.h
        src/Bitmap/BitmapProcessing.h
        src/Bitmap/BitmapProcessing.cpp
        src/Bitmap/TiledMask.h
        src/Bitmap/TiledMask.cpp
        src/Bitmap/TiledMaskEditor.h
        src/Bitmap/TiledMaskEditor.cpp
        src/Bitmap/RasterProcessingTypes.cpp
        src/Document/LayerAppearance.cpp
        src/Bitmap/ChunkedBitmapEditor.cpp
        src/Bitmap/ChunkedBitmapEditor.h
        src/Camera/CameraRaw.cpp
        src/Camera/CameraRaw.h
        src/ControlNet/ControlNet.h
        src/ControlNet/Mlsd.h
        src/ControlNet/Mlsd.cpp
        src/ControlNet/Canny.h
        src/ControlNet/Canny.cpp
        src/ControlNet/Scribble.h
        src/ControlNet/Scribble.cpp
        src/ControlNet/LineArt.h
        src/ControlNet/LineArt.cpp
        src/ControlNet/NormalMap.h
        src/ControlNet/NormalMap.cpp
        src/ControlNet/Shuffle.h
        src/ControlNet/Shuffle.cpp
        src/ControlNet/Tile.h
        src/ControlNet/Tile.cpp
        src/ControlNet/Reference.h
        src/ControlNet/Reference.cpp
        src/ControlNet/ControlNetParameters.h
        src/ControlNet/ControlNetParameters.cpp
        src/ControlNet/IpAdapter.h
        src/ControlNet/IpAdapter.cpp
        src/ControlNet/Depth.h
        src/ControlNet/Depth.cpp
        src/ControlNet/Pose.h
        src/ControlNet/Pose.cpp
        src/ControlNet/SemanticSegment.cpp
        src/ControlNet/SemanticSegment.h
        src/Document/Document.cpp
        src/Document/Document.h
        src/Document/DocumentNote.h
        src/Document/DocumentCount.h
        src/Document/ColorEncoding.h
        src/Document/CanvasOperations.h
        src/Document/CanvasGeometry.h
        src/Document/CanvasGeometry.cpp
        src/Document/TransparentBoundsScanner.h
        src/Document/TransparentBoundsScanner.cpp
        src/Document/CanvasContentBoundsQuery.h
        src/Document/CanvasContentBoundsQuery.cpp
        src/Document/DocumentCloneTransaction.h
        src/Document/DocumentCloneTransaction.cpp
        src/Document/LayerTransactions.cpp
        src/Document/LayerTransactions.h
        src/Document/LayerLayout.cpp
        src/Document/LayerLayout.h
        src/Document/LayerSliceLayout.cpp
        src/Document/LayerSliceLayout.h
        src/Document/ShapeCombinationPlan.cpp
        src/Document/ShapeCombinationPlan.h
        src/Document/ShapeMerge.cpp
        src/Document/ShapeMerge.h
        src/Document/AlphaPathTrace.cpp
        src/Document/AlphaPathTrace.h
        src/Document/EmptyLayerCleanup.cpp
        src/Document/EmptyLayerCleanup.h
        src/Document/AppearanceBake.cpp
        src/Document/AppearanceBake.h
        third_party/clipper2/src/clipper.engine.cpp
        src/Document/LayerMaskOperations.cpp
        src/Document/LayerMaskOperations.h
        src/Document/LayerStyleStack.h
        src/Document/LayerStyleStack.cpp
        src/Render/LayerRasterizationPass.cpp
        src/Render/LayerRasterizationPass.h
        src/Render/LayerSliceBuilder.cpp
        src/Render/LayerSliceBuilder.h
        src/Render/LayerStyleEvaluator.cpp
        src/Render/LayerStyleEvaluator.h
        src/Document/CanvasSampling.cpp
        src/Document/CanvasSampling.h
        src/Document/VideoSourceFramePlan.cpp
        src/Document/VideoSourceFramePlan.h
        src/Document/DocumentEditor.cpp
        src/Document/LinkedAssetResolver.cpp
        src/Document/SelectionLayerRelations.cpp
        src/Document/LayerQueryIndex.cpp
        src/Document/ArtboardEditor.cpp
        src/Document/ArtboardEditor_p.hpp
        src/Document/DocumentEditor.h
        src/File/DocumentFile.cpp
        src/File/DocumentFile.h
        src/File/IiscUpgrade.cpp
        src/File/IiscUpgrade.h
        src/File/IiscInput.cpp
        src/File/IiscInput_p.hpp
        src/Layered/LayeredDocumentCodec.cpp
        src/Layered/LayeredDocumentCodec.h
        src/Layered/OpenRasterParser.cpp
        src/Layered/OpenRasterParser_p.hpp
        src/Layered/PsdParser.cpp
        src/Layered/PsdParser_p.hpp
        src/Layered/PsdPixelAspect_p.cpp
        src/Layered/PsdPixelAspect_p.hpp
        src/Layered/PsdMask_p.hpp
        src/Layered/PsdWriter.cpp
        src/Layered/PsdWriter_p.hpp
        src/Media/MediaIo.cpp
        src/Media/MediaIo.h
        src/Media/MediaIo_p.hpp
        src/Metadata/StableDiffusionGenerationParameters.cpp
        src/Metadata/StableDiffusionGenerationParameters.h
        src/Metadata/StableDiffusionMetadata.cpp
        src/Metadata/StableDiffusionMetadata.h
        src/Metadata/PublicationMetadata.h
        src/Render/FrameRenderer.cpp
        src/Render/FrameRenderer.h
        src/Render/FrameComposite.cpp
        src/Render/FrameComposite.h
        src/Render/LayerExchange.cpp
        src/Render/LayerExchange.h
        src/Bitmap/ChannelExchange.cpp
        src/Bitmap/ChannelExchange.h
        src/Serialization/IiscCodec.cpp
        src/Serialization/IiscCodec.h
        src/Timeline/TimelineEditor.cpp
        src/Timeline/TimelineEditor.h
        src/Timeline/TimelineInterchange.cpp
        src/Timeline/TimelineInterchange.h
        src/Timeline/TimelineXmlWriter.cpp
        src/Timeline/TimelineXmlWriter_p.hpp
        src/Timeline/TimelineProject.cpp
        src/Timeline/TimelineProject.h
        src/Timeline/TimelineProjectCodec_p.cpp
        src/Timeline/TimelineProjectCodec_p.hpp
        src/Timeline/TimelineProjectFields_p.hpp
        src/Timeline/SequencePlanning.cpp
        src/Timeline/SequencePlanning.h
        src/Timeline/FrameMatching.cpp
        src/Timeline/FrameMatching.h
        src/Validation/Validation.cpp
        src/Validation/Validation.h
        src/Vector/VectorEditor.cpp
        src/Vector/VectorEditor.h
        src/Vector/SvgParser.cpp
        src/Vector/SvgParser_p.hpp
        src/Vector/VectorCodec.cpp
        src/Vector/VectorCodec.h
        src/Video/VideoCodec.cpp
        src/Video/VideoCodec.h)
add_library(iiSharedCanvas::Core ALIAS iiSharedCanvasCore)
add_library(iiSharedCanvas ${IISHAREDCANVAS_LIBRARY_TYPE} src/Compatibility.cpp)
if(WIN32 AND IISHAREDCANVAS_BUILD_SHARED)
    # The facade has only an anchor; exporting it makes MSVC emit the import
    # library required by the existing iiSharedCanvas::iiSharedCanvas target.
    set_target_properties(iiSharedCanvas PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()
if(IISHAREDCANVAS_BUILD_SHARED)
    foreach(canvas_target IN ITEMS iiSharedCanvas iiSharedCanvasCore)
        if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
            set_target_properties(${canvas_target} PROPERTIES FRAMEWORK TRUE)
        elseif(EMSCRIPTEN)
            target_compile_options(${canvas_target} PRIVATE -fPIC)
            target_link_options(${canvas_target} PRIVATE -sSIDE_MODULE=1)
        endif()
    endforeach()
endif()
set_target_properties(iiSharedCanvas PROPERTIES VERSION ${PROJECT_VERSION}
    SOVERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}"
    INSTALL_RPATH_USE_LINK_PATH TRUE)
target_compile_features(iiSharedCanvas PRIVATE cxx_std_23)
add_library(iiSharedCanvas::iiSharedCanvas ALIAS iiSharedCanvas)
target_link_libraries(iiSharedCanvas PUBLIC iiSharedCanvasCore)

if(APPLE AND IISHAREDCANVAS_LIBRARY_TYPE STREQUAL "SHARED")
    # Keep the legacy dylib's public symbol lookup valid after moving its
    # implementations into Core/Quick. Backend consumers never link this facade.
    target_link_options(iiSharedCanvas PRIVATE "LINKER:-reexport_library,$<TARGET_FILE:iiSharedCanvasCore>")
    set_property(TARGET iiSharedCanvas APPEND PROPERTY INSTALL_RPATH "@loader_path")
endif()

generate_export_header(iiSharedCanvasCore BASE_NAME iiSharedCanvas
        EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/generated/iiSharedCanvas/Export.h")

target_compile_features(iiSharedCanvasCore PUBLIC cxx_std_23)
target_include_directories(iiSharedCanvasCore PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/generated>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/iiSharedCanvas>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(iiSharedCanvasCore PUBLIC
        iiFileProvider::iiFileProvider
        iiPaintEngine::iiPaintEngine
        Qt6::Core Qt6::Gui)
target_link_libraries(iiSharedCanvasCore PRIVATE ZLIB::ZLIB libzip::zip iiFileProvider::Native iiSDKCore::Contracts)
target_include_directories(iiSharedCanvasCore SYSTEM PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/boost_multiprecision/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/fast_float"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/clipper2/include")
target_compile_definitions(iiSharedCanvasCore PRIVATE BOOST_MP_STANDALONE=1)
if((APPLE OR UNIX) AND NOT EMSCRIPTEN)
    target_link_options(iiSharedCanvasCore INTERFACE
            "LINKER:-rpath,$<TARGET_FILE_DIR:iiFileProvider::Native>"
            "LINKER:-rpath,$<TARGET_FILE_DIR:iiPaintEngine::iiPaintEngine>")
endif()

set_target_properties(iiSharedCanvasCore PROPERTIES
        EXPORT_NAME Core OUTPUT_NAME iiSharedCanvasCore
        AUTOMOC OFF
        EXPORT_NO_SYSTEM TRUE
        VERSION ${PROJECT_VERSION}
        SOVERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}")
set_target_properties(iiSharedCanvasCore PROPERTIES INTERFACE_IISHAREDCANVAS_ABI legacy)
set_property(TARGET iiSharedCanvasCore APPEND PROPERTY COMPATIBLE_INTERFACE_STRING IISHAREDCANVAS_ABI)
set_property(TARGET iiSharedCanvasCore APPEND PROPERTY
        BUILD_RPATH "$<TARGET_FILE_DIR:iiPaintEngine::iiPaintEngine>")
if(APPLE)
    set_property(TARGET iiSharedCanvasCore APPEND PROPERTY INSTALL_RPATH
            "@loader_path/../../iiPaintEngine/lib"
            "@loader_path/../../iiPaintEngine/platforms/macos/lib")
elseif(UNIX)
    set_property(TARGET iiSharedCanvasCore APPEND PROPERTY INSTALL_RPATH
            "$ORIGIN/../../iiPaintEngine/lib"
            "$ORIGIN/../../iiPaintEngine/platforms/linux/lib")
endif()

set_property(TARGET iiSharedCanvasCore APPEND PROPERTY
        INSTALL_RPATH "$<TARGET_FILE_DIR:iiPaintEngine::iiPaintEngine>"
        "$<TARGET_FILE_DIR:iiFileProvider::iiFileProvider>")


if(IISHAREDCANVAS_BUILD_QUICK)
    add_library(iiSharedCanvasQuick ${IISHAREDCANVAS_LIBRARY_TYPE}
        src/QtAdapter/CanvasItem.cpp src/QtAdapter/CanvasItem.h
        src/QtAdapter/BitmapItem.cpp src/QtAdapter/BitmapItem.h
        src/QtAdapter/AsyncFrameRenderer.cpp src/QtAdapter/AsyncFrameRenderer.h)
    if(IISHAREDCANVAS_BUILD_SHARED)
        if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
            set_target_properties(iiSharedCanvasQuick PROPERTIES FRAMEWORK TRUE)
        elseif(EMSCRIPTEN)
            target_compile_options(iiSharedCanvasQuick PRIVATE -fPIC)
            target_link_options(iiSharedCanvasQuick PRIVATE -sSIDE_MODULE=1)
        endif()
    endif()
    add_library(iiSharedCanvas::Quick ALIAS iiSharedCanvasQuick)
    generate_export_header(iiSharedCanvasQuick BASE_NAME iiSharedCanvasQuick
        EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/generated/iiSharedCanvas/QuickExport.h")
    target_compile_features(iiSharedCanvasQuick PUBLIC cxx_std_23)
    target_link_libraries(iiSharedCanvasQuick PUBLIC iiSharedCanvasCore Qt6::Qml Qt6::Quick)
    target_link_libraries(iiSharedCanvas PUBLIC iiSharedCanvasQuick)
    if(APPLE AND IISHAREDCANVAS_LIBRARY_TYPE STREQUAL "SHARED")
        target_link_options(iiSharedCanvas PRIVATE "LINKER:-reexport_library,$<TARGET_FILE:iiSharedCanvasQuick>")
    endif()
    set_target_properties(iiSharedCanvasQuick PROPERTIES EXPORT_NAME Quick AUTOMOC ON
        VERSION ${PROJECT_VERSION} SOVERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}"
        INSTALL_RPATH_USE_LINK_PATH TRUE)
    if(APPLE)
        set_property(TARGET iiSharedCanvasQuick APPEND PROPERTY INSTALL_RPATH "@loader_path")
    elseif(UNIX)
        set_property(TARGET iiSharedCanvasQuick APPEND PROPERTY INSTALL_RPATH "$ORIGIN")
    endif()
    install(TARGETS iiSharedCanvasQuick EXPORT iiSharedCanvasTargets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} FRAMEWORK DESTINATION ${CMAKE_INSTALL_LIBDIR})
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/generated/iiSharedCanvas/QuickExport.h"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/iiSharedCanvas)
endif()

add_executable(iisc-import tools/iisc-import.cpp)
target_link_libraries(iisc-import PRIVATE iiSharedCanvas::Core)
# Keep the configured external Qt/framework runtime paths in a host install,
# in addition to the relocatable sibling library path below.
set_target_properties(iisc-import PROPERTIES INSTALL_RPATH_USE_LINK_PATH TRUE)
if(APPLE)
    set_property(TARGET iisc-import APPEND PROPERTY INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
elseif(UNIX)
    set_property(TARGET iisc-import APPEND PROPERTY INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
endif()
install(TARGETS iisc-import RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(iisc-export-psd tools/iisc-export-psd.cpp)
target_sources(iisc-export-psd PRIVATE tools/IiscInput.cpp tools/IiscInput_p.hpp)
target_link_libraries(iisc-export-psd PRIVATE iiSharedCanvas::Core)
set_target_properties(iisc-export-psd PROPERTIES INSTALL_RPATH_USE_LINK_PATH TRUE)
if(APPLE)
    set_property(TARGET iisc-export-psd APPEND PROPERTY INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
elseif(UNIX)
    set_property(TARGET iisc-export-psd APPEND PROPERTY INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
endif()
install(TARGETS iisc-export-psd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(iisc-export-timeline tools/iisc-export-timeline.cpp)
target_sources(iisc-export-timeline PRIVATE tools/IiscInput.cpp tools/IiscInput_p.hpp)
target_link_libraries(iisc-export-timeline PRIVATE iiSharedCanvas::Core)
set_target_properties(iisc-export-timeline PROPERTIES INSTALL_RPATH_USE_LINK_PATH TRUE)
if(APPLE)
    set_property(TARGET iisc-export-timeline APPEND PROPERTY INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
elseif(UNIX)
    set_property(TARGET iisc-export-timeline APPEND PROPERTY INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
endif()
install(TARGETS iisc-export-timeline RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(iisc-upgrade tools/iisc-upgrade.cpp)
target_link_libraries(iisc-upgrade PRIVATE iiSharedCanvas::Core)
set_target_properties(iisc-upgrade PROPERTIES INSTALL_RPATH_USE_LINK_PATH TRUE)
if(APPLE)
    set_property(TARGET iisc-upgrade APPEND PROPERTY INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
elseif(UNIX)
    set_property(TARGET iisc-upgrade APPEND PROPERTY INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
endif()
install(TARGETS iisc-upgrade RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(TARGETS iiSharedCanvas iiSharedCanvasCore
        EXPORT iiSharedCanvasTargets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} FRAMEWORK DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES src/iiSharedCanvas.h src/iiSharedCanvasCore.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/iiSharedCanvas)
install(DIRECTORY src/Audio src/Bitmap src/Camera src/ControlNet src/Document src/File src/Layered src/Media src/Metadata src/QtAdapter src/Render src/Serialization src/Timeline src/Validation src/Vector src/Video
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/iiSharedCanvas
        FILES_MATCHING PATTERN "*.h" PATTERN "*_p.h" EXCLUDE)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/generated/iiSharedCanvas/Export.h"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/iiSharedCanvas)
install(EXPORT iiSharedCanvasTargets
        FILE iiSharedCanvasTargets.cmake
        NAMESPACE iiSharedCanvas::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/iiSharedCanvas)
install(FILES cmake/iiSharedCanvasAppleQtCompatibility.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/iiSharedCanvas)
install(FILES LICENSE NOTICE.md
        DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/iiSharedCanvas)
install(FILES third_party/fast_float/LICENSE-MIT third_party/fast_float/UPSTREAM.md
        DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/iiSharedCanvas/fast_float)
install(FILES third_party/boost_multiprecision/LICENSE third_party/boost_multiprecision/UPSTREAM.md
        DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/iiSharedCanvas/boost_multiprecision)
install(FILES third_party/clipper2/LICENSE
        DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/iiSharedCanvas/clipper2)
install(FILES docs/LAYER_COMPOSITING.md docs/PHOTOSHOP_LAYER_COMPARISON.md docs/FOUR_LAYER_TYPES.md docs/DYNAMIC_FRAME_CONTENT.md docs/ARTBOARDS.md docs/ARTBOARD_PRESENTATION.md docs/CONTROLNET_PARAMETERS.md docs/IP_ADAPTER.md docs/REFERENCE.md docs/TILE.md docs/SHUFFLE.md docs/NORMAL_MAP.md docs/MLSD.md docs/BINARY_LINE_CONTROL.md docs/LINE_ART.md docs/DEPTH.md docs/POSE.md docs/SEMANTIC_SEGMENT.md docs/CANVAS_MEDIA.md docs/AUDIO_TIMELINE.md README.md docs/API.md docs/BLUEPRINT.md docs/FORMAT.md docs/DEPENDENCIES.md docs/PERSISTENCE.md docs/MEDIA_IO.md docs/BuildComponents.md
        docs/RASTER_SAMPLING.md docs/OPENRASTER_IMPORT.md docs/PSD_IMPORT.md docs/LAYERED_IMPORT_CLI.md
        docs/PSD_EXPORT.md docs/PSD_EXPORT_CLI.md docs/IISC_UPGRADE_CLI.md
        docs/DOCUMENT_PREVIEWS.md
        docs/DOCUMENT_ASSET_CONTROL.md docs/DOCUMENT_ASSET_CONTROL.agent.json
        docs/SELECTION_LAYER_RELATIONSHIPS.md docs/SELECTION_LAYER_RELATIONSHIPS.agent.json
        docs/LAYER_EDIT_OPERATIONS.md docs/LAYER_EDIT_OPERATIONS.agent.json
        docs/CHANNEL_EXCHANGE.md docs/CHANNEL_EXCHANGE.agent.json
        docs/SEQUENCE_OPERATIONS.md docs/SEQUENCE_OPERATIONS.agent.json
        docs/PUBLICATION_METADATA.md
        docs/BITMAP_INPUT.md
        docs/BITMAP_WET_BRUSH.md
        docs/BITMAP_CLOCK.md
        docs/TIMELINE_INTERCHANGE.md docs/TIMELINE_INTERCHANGE_CLI.md docs/TIMELINE_XML.md
        DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/iiSharedCanvas)

configure_package_config_file(
        cmake/iiSharedCanvasConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/iiSharedCanvasConfig.cmake"
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/iiSharedCanvas)
write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/iiSharedCanvasConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMinorVersion)
install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/iiSharedCanvasConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/iiSharedCanvasConfigVersion.cmake"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/iiSharedCanvas)

if(BUILD_TESTING)
    if(MINGW AND IISHAREDCANVAS_BUILD_SHARED)
        add_test(NAME iiSharedCanvas.WindowsHistoryExport COMMAND "${CMAKE_COMMAND}"
            "-DNM=${CMAKE_NM}" "-DIMPORT_LIBRARY=$<TARGET_LINKER_FILE:iiSharedCanvasNative>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/windows_history_export.cmake")
    endif()
    add_test(NAME iiSharedCanvas.PackageVersion COMMAND "${CMAKE_COMMAND}"
        "-DVERSION_FILE=${CMAKE_CURRENT_BINARY_DIR}/iiSharedCanvasConfigVersion.cmake"
        "-DTEST_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/tests/package-version"
        "-DCANVAS_VERSION=${PROJECT_VERSION}" "-DCANVAS_MAJOR=${PROJECT_VERSION_MAJOR}"
        "-DCANVAS_MINOR=${PROJECT_VERSION_MINOR}" "-DCANVAS_PATCH=${PROJECT_VERSION_PATCH}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/PackageVersion.cmake")
    if(IISHAREDCANVAS_BUILD_SHARED)
        foreach(canvas_target IN ITEMS iiSharedCanvas iiSharedCanvasCore)
            add_test(NAME ${canvas_target}.shared_type COMMAND "${CMAKE_COMMAND}"
                "-DTARGET_TYPE=$<TARGET_PROPERTY:${canvas_target},TYPE>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/shared_target_type.cmake")
        endforeach()
    endif()
    if(UNIX)
        add_test(NAME iiSharedCanvas.InstallScript
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/InstallScriptTest.sh")
    endif()
    if(WIN32)
        add_library(iiSharedCanvasWindowsHeaderMacros OBJECT tests/WindowsHeaderMacrosTest.cpp)
        target_link_libraries(iiSharedCanvasWindowsHeaderMacros PRIVATE iiSharedCanvas::Core)
        if(MSVC)
            target_compile_options(iiSharedCanvasWindowsHeaderMacros PRIVATE /we4273)
        endif()
    endif()
    add_executable(iiSharedCanvasIiscUpgradeCliTest tests/IiscUpgradeCliTest.cpp)
    target_link_libraries(iiSharedCanvasIiscUpgradeCliTest PRIVATE iiSharedCanvas::iiSharedCanvas SQLite3::SQLite3)
    target_compile_definitions(iiSharedCanvasIiscUpgradeCliTest PRIVATE
        IISHAREDCANVAS_UPGRADE_EXECUTABLE="$<TARGET_FILE:iisc-upgrade>"
        IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
    add_dependencies(iiSharedCanvasIiscUpgradeCliTest iisc-upgrade)
    add_test(NAME iiSharedCanvas.IiscUpgradeCli COMMAND iiSharedCanvasIiscUpgradeCliTest)
    foreach(import_test LayeredDocumentCodec OpenRasterImport PsdLayeredImport LayeredImportCli PsdExport PsdExportCli TimelineInterchange TimelineInterchangeCli)
        add_executable(iiSharedCanvas${import_test}Test tests/${import_test}Test.cpp)
        target_compile_definitions(iiSharedCanvas${import_test}Test PRIVATE
                IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
        target_link_libraries(iiSharedCanvas${import_test}Test PRIVATE iiSharedCanvas::iiSharedCanvas)
        add_test(NAME iiSharedCanvas.${import_test} COMMAND iiSharedCanvas${import_test}Test)
        set_tests_properties(iiSharedCanvas.${import_test} PROPERTIES
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endforeach()
    target_link_libraries(iiSharedCanvasOpenRasterImportTest PRIVATE libzip::zip)
    target_link_libraries(iiSharedCanvasPsdLayeredImportTest PRIVATE ZLIB::ZLIB)
    target_compile_definitions(iiSharedCanvasLayeredImportCliTest PRIVATE
            IISHAREDCANVAS_IMPORT_EXECUTABLE="$<TARGET_FILE:iisc-import>")
    add_dependencies(iiSharedCanvasLayeredImportCliTest iisc-import)
    target_link_libraries(iiSharedCanvasPsdExportCliTest PRIVATE SQLite3::SQLite3)
    target_compile_definitions(iiSharedCanvasPsdExportCliTest PRIVATE
            IISHAREDCANVAS_EXPORT_PSD_EXECUTABLE="$<TARGET_FILE:iisc-export-psd>")
    add_dependencies(iiSharedCanvasPsdExportCliTest iisc-export-psd)
    target_link_libraries(iiSharedCanvasTimelineInterchangeCliTest PRIVATE SQLite3::SQLite3)
    target_compile_definitions(iiSharedCanvasTimelineInterchangeCliTest PRIVATE
            IISHAREDCANVAS_EXPORT_TIMELINE_EXECUTABLE="$<TARGET_FILE:iisc-export-timeline>")
    add_dependencies(iiSharedCanvasTimelineInterchangeCliTest iisc-export-timeline)
    add_executable(iiSharedCanvasTimelineXmlWriterTest tests/TimelineXmlWriterTest.cpp src/Timeline/TimelineXmlWriter.cpp)
    target_link_libraries(iiSharedCanvasTimelineXmlWriterTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    target_compile_definitions(iiSharedCanvasTimelineXmlWriterTest PRIVATE
            IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
    add_test(NAME iiSharedCanvas.TimelineXmlWriter COMMAND iiSharedCanvasTimelineXmlWriterTest)

    foreach(codec Bitmap Vector Video)
        add_executable(iiSharedCanvas${codec}CodecTest tests/${codec}CodecTest.cpp)
        target_compile_definitions(iiSharedCanvas${codec}CodecTest PRIVATE
                IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
        target_link_libraries(iiSharedCanvas${codec}CodecTest PRIVATE iiSharedCanvas::iiSharedCanvas)
        add_test(NAME iiSharedCanvas.${codec}Codec COMMAND iiSharedCanvas${codec}CodecTest)
        set_tests_properties(iiSharedCanvas.${codec}Codec PROPERTIES
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endforeach()
    set_tests_properties(iiSharedCanvas.VideoCodec PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(iiSharedCanvasDocumentFileTest tests/DocumentFileTest.cpp)
    target_compile_definitions(iiSharedCanvasDocumentFileTest PRIVATE
            IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
    target_link_libraries(iiSharedCanvasDocumentFileTest PRIVATE
            iiSharedCanvas::iiSharedCanvas SQLite3::SQLite3)
    add_test(NAME iiSharedCanvas.DocumentFile COMMAND iiSharedCanvasDocumentFileTest)
    set_tests_properties(iiSharedCanvas.DocumentFile PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    find_package(Threads REQUIRED)
    add_executable(iiSharedCanvasSourceAccessTest tests/SourceAccessTest.cpp)
    target_link_libraries(iiSharedCanvasSourceAccessTest PRIVATE iiSharedCanvas::Core iiFileProvider::Native Threads::Threads SQLite3::SQLite3)
    target_compile_definitions(iiSharedCanvasSourceAccessTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.SourceAccess COMMAND iiSharedCanvasSourceAccessTest)
    set_tests_properties(iiSharedCanvas.SourceAccess PROPERTIES TIMEOUT 20)

    add_executable(iiSharedCanvasStableDiffusionGenerationParametersTest
            tests/StableDiffusionGenerationParametersTest.cpp)
    target_link_libraries(iiSharedCanvasStableDiffusionGenerationParametersTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.StableDiffusionGenerationParameters
            COMMAND iiSharedCanvasStableDiffusionGenerationParametersTest)

    add_executable(iiSharedCanvasStableDiffusionMetadataTest
            tests/StableDiffusionMetadataTest.cpp)
    target_link_libraries(iiSharedCanvasStableDiffusionMetadataTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.StableDiffusionMetadata
            COMMAND iiSharedCanvasStableDiffusionMetadataTest)

    add_executable(iiSharedCanvasCameraRawTest
            tests/CameraRawTest.cpp)
    target_link_libraries(iiSharedCanvasCameraRawTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.CameraRaw
            COMMAND iiSharedCanvasCameraRawTest)

    add_executable(iiSharedCanvasTimelineProjectTest
            tests/TimelineProjectTest.cpp)
    target_link_libraries(iiSharedCanvasTimelineProjectTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.TimelineProject
            COMMAND iiSharedCanvasTimelineProjectTest)

    add_executable(iiSharedCanvasTimelineEditorTest
            tests/TimelineEditorTest.cpp)
    target_link_libraries(iiSharedCanvasTimelineEditorTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.TimelineEditor
            COMMAND iiSharedCanvasTimelineEditorTest)

    foreach(audio_test AudioCodec AudioInterchange DocumentAudio AudioPersistence)
        add_executable(iiSharedCanvas${audio_test}Test tests/${audio_test}Test.cpp)
        target_link_libraries(iiSharedCanvas${audio_test}Test PRIVATE iiSharedCanvas::iiSharedCanvas SQLite3::SQLite3)
        target_compile_definitions(iiSharedCanvas${audio_test}Test PRIVATE
            IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
        add_test(NAME iiSharedCanvas.${audio_test} COMMAND iiSharedCanvas${audio_test}Test)
        set_tests_properties(iiSharedCanvas.${audio_test} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endforeach()

    add_executable(iiSharedCanvasDocumentModelTest
            tests/DocumentModelTest.cpp)
    target_link_libraries(iiSharedCanvasDocumentModelTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.DocumentModel
            COMMAND iiSharedCanvasDocumentModelTest)

    add_executable(iiSharedCanvasDocumentEditorTest
            tests/DocumentEditorTest.cpp)
    target_link_libraries(iiSharedCanvasDocumentEditorTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.DocumentEditor
            COMMAND iiSharedCanvasDocumentEditorTest)

    add_executable(iiSharedCanvasValidationTest
            tests/ValidationTest.cpp)
    target_link_libraries(iiSharedCanvasValidationTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.Validation
            COMMAND iiSharedCanvasValidationTest)

    add_executable(iiSharedCanvasPublicApiTest
            tests/PublicApiTest.cpp)
    target_include_directories(iiSharedCanvasPublicApiTest BEFORE PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/foreign-headers")
    target_link_libraries(iiSharedCanvasPublicApiTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.PublicApi
            COMMAND iiSharedCanvasPublicApiTest)

    add_executable(iiSharedCanvasBitmapEditorTest
            tests/BitmapEditorTest.cpp)
    target_link_libraries(iiSharedCanvasBitmapEditorTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.BitmapEditor
            COMMAND iiSharedCanvasBitmapEditorTest)
    add_executable(iiSharedCanvasProjectedStrokeTest tests/ProjectedStrokeTest.cpp)
    target_link_libraries(iiSharedCanvasProjectedStrokeTest PRIVATE iiSharedCanvas)
    add_test(NAME iiSharedCanvas.ProjectedStroke COMMAND iiSharedCanvasProjectedStrokeTest)

    add_executable(iiSharedCanvasBitmapInputTest tests/BitmapInputTest.cpp)
    target_link_libraries(iiSharedCanvasBitmapInputTest PRIVATE iiSharedCanvas::iiSharedCanvas iiFileProvider::Native)
    target_compile_definitions(iiSharedCanvasBitmapInputTest PRIVATE
        IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/bitmap-input-output")
    add_test(NAME iiSharedCanvas.BitmapInput COMMAND iiSharedCanvasBitmapInputTest)
    add_executable(iiSharedCanvasBitmapWetBrushTest tests/BitmapWetBrushTest.cpp)
    target_link_libraries(iiSharedCanvasBitmapWetBrushTest PRIVATE iiSharedCanvas::iiSharedCanvas iiFileProvider::Native)
    target_compile_definitions(iiSharedCanvasBitmapWetBrushTest PRIVATE
        IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/bitmap-wet-output")
    add_test(NAME iiSharedCanvas.BitmapWetBrush COMMAND iiSharedCanvasBitmapWetBrushTest)
    add_executable(iiSharedCanvasBitmapClockTest tests/BitmapClockTest.cpp)
    target_link_libraries(iiSharedCanvasBitmapClockTest PRIVATE iiSharedCanvas::iiSharedCanvas iiFileProvider::Native)
    target_compile_definitions(iiSharedCanvasBitmapClockTest PRIVATE
        IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/bitmap-clock-output")
    add_test(NAME iiSharedCanvas.BitmapClock COMMAND iiSharedCanvasBitmapClockTest)

    add_executable(iiSharedCanvasVectorEditorTest
            tests/VectorEditorTest.cpp)
    target_link_libraries(iiSharedCanvasVectorEditorTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.VectorEditor
            COMMAND iiSharedCanvasVectorEditorTest)

    add_executable(iiSharedCanvasBitmapItemRenderTest
            tests/BitmapItemRenderTest.cpp)
    target_compile_definitions(iiSharedCanvasBitmapItemRenderTest PRIVATE
            IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
    target_link_libraries(iiSharedCanvasBitmapItemRenderTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.BitmapItemRender
            COMMAND iiSharedCanvasBitmapItemRenderTest)
    set_tests_properties(iiSharedCanvas.BitmapItemRender PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(iiSharedCanvasFrameRendererTest
            tests/FrameRendererTest.cpp)
    add_executable(iiSharedCanvasRasterSamplingTest tests/RasterSamplingTest.cpp)
    target_link_libraries(iiSharedCanvasRasterSamplingTest PRIVATE iiSharedCanvas::iiSharedCanvas iiFileProvider::Native)
    target_compile_definitions(iiSharedCanvasRasterSamplingTest PRIVATE
        IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}")
    add_test(NAME iiSharedCanvas.RasterSampling COMMAND iiSharedCanvasRasterSamplingTest)
    add_executable(iiSharedCanvasBitmapProcessingTest tests/BitmapProcessingTest.cpp)
    target_link_libraries(iiSharedCanvasBitmapProcessingTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.BitmapProcessing COMMAND iiSharedCanvasBitmapProcessingTest)
    target_link_libraries(iiSharedCanvasFrameRendererTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.FrameRenderer
            COMMAND iiSharedCanvasFrameRendererTest)

    add_executable(iiSharedCanvasCanvasItemRenderTest
            tests/CanvasItemRenderTest.cpp)
    target_compile_definitions(iiSharedCanvasCanvasItemRenderTest PRIVATE
            IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output"
            IISHAREDCANVAS_LEGACY_QML_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/Legacy/CanvasItemQmlFixture.qml")
    target_link_libraries(iiSharedCanvasCanvasItemRenderTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.CanvasItemRender
            COMMAND iiSharedCanvasCanvasItemRenderTest)
    set_tests_properties(iiSharedCanvas.CanvasItemRender PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(iiSharedCanvasCanvasItemArtboardFocusTest tests/CanvasItemArtboardFocusTest.cpp)
    target_link_libraries(iiSharedCanvasCanvasItemArtboardFocusTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.CanvasItemArtboardFocus COMMAND iiSharedCanvasCanvasItemArtboardFocusTest)
    set_tests_properties(iiSharedCanvas.CanvasItemArtboardFocus PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(iiSharedCanvasIiscCodecTest
            tests/IiscCodecTest.cpp)
    target_link_libraries(iiSharedCanvasIiscCodecTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.IiscCodec
            COMMAND iiSharedCanvasIiscCodecTest)

    add_executable(iiSharedCanvasInfiniteCanvasTest
            tests/InfiniteCanvasTest.cpp)
    target_link_libraries(iiSharedCanvasInfiniteCanvasTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.InfiniteCanvas
            COMMAND iiSharedCanvasInfiniteCanvasTest)
    set_tests_properties(iiSharedCanvas.InfiniteCanvas PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(iiSharedCanvasAsyncFrameRendererTest
            tests/AsyncFrameRendererTest.cpp)
    target_link_libraries(iiSharedCanvasAsyncFrameRendererTest PRIVATE
            iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.AsyncFrameRenderer
            COMMAND iiSharedCanvasAsyncFrameRendererTest)

    add_test(NAME iiSharedCanvas.ProjectContract
            COMMAND ${CMAKE_COMMAND}
                    -DIISHAREDCANVAS_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/ProjectContractTest.cmake)
endif()

if(BUILD_TESTING)
    add_executable(iiSharedCanvasAuthorshipTest tests/AuthorshipTest.cpp)
    target_link_libraries(iiSharedCanvasAuthorshipTest PRIVATE iiSharedCanvas::iiSharedCanvas)
    add_test(NAME iiSharedCanvas.Authorship COMMAND iiSharedCanvasAuthorshipTest)
endif()

if(BUILD_TESTING)
    add_executable(iiSharedCanvasChannelExchangeTest tests/ChannelExchangeTest.cpp)
    target_compile_definitions(iiSharedCanvasChannelExchangeTest PRIVATE IISC_EXCHANGE_SKIP_HISTORY=1)
    target_link_libraries(iiSharedCanvasChannelExchangeTest PRIVATE iiSharedCanvas::Core)
    add_test(NAME iiSharedCanvas.ChannelExchange COMMAND iiSharedCanvasChannelExchangeTest)
endif()

if(BUILD_TESTING)
    add_executable(iiSharedCanvasLayerCompositingTest tests/LayerCompositingTest.cpp)
    target_link_libraries(iiSharedCanvasLayerCompositingTest PRIVATE iiSharedCanvas::iiSharedCanvas iiFileProvider::Native)
    target_compile_definitions(iiSharedCanvasLayerCompositingTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
    add_test(NAME iiSharedCanvas.LayerCompositing COMMAND iiSharedCanvasLayerCompositingTest)
endif()



if(BUILD_TESTING)
    add_executable(iiSharedCanvasMaskStackTest tests/MaskStackTest.cpp)
    target_link_libraries(iiSharedCanvasMaskStackTest PRIVATE iiSharedCanvas::iiSharedCanvas iiFileProvider::Native)
    target_compile_definitions(iiSharedCanvasMaskStackTest PRIVATE IISHAREDCANVAS_TEST_OUTPUT_DIR="${_iisc_test_work}/test-output")
    add_test(NAME iiSharedCanvas.MaskStack COMMAND iiSharedCanvasMaskStackTest)
endif()

# A host shell may force an older SDK with the same ABI through its loader path.
# Source tests must exercise this build, preserving all other dependency paths.
if(BUILD_TESTING AND (APPLE OR UNIX))
    get_property(_canvas_tests DIRECTORY PROPERTY TESTS)
    if(APPLE)
        set(_canvas_loader_path DYLD_LIBRARY_PATH)
    else()
        set(_canvas_loader_path LD_LIBRARY_PATH)
    endif()
    set_tests_properties(${_canvas_tests} PROPERTIES ENVIRONMENT_MODIFICATION
        "${_canvas_loader_path}=path_list_prepend:$<TARGET_FILE_DIR:iiSharedCanvasCore>;${_canvas_loader_path}=path_list_prepend:$<TARGET_FILE_DIR:iiPaintEngine::iiPaintEngine>;${_canvas_loader_path}=path_list_prepend:$<TARGET_FILE_DIR:iiFileProvider::iiFileProvider>;${_canvas_loader_path}=path_list_prepend:$<TARGET_FILE_DIR:iiFileProvider::Native>")
    unset(_canvas_tests)
    unset(_canvas_loader_path)
endif()
