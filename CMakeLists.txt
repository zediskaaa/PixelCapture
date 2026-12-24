cmake_minimum_required(VERSION 3.25)

project(PixelCapture VERSION 1.2.3 DESCRIPTION "High-quality Windows screen recorder" LANGUAGES CXX RC)

if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "PixelCapture builds with MSVC on Windows only.")
endif()

option(PIXELCAPTURE_BUILD_APP "Build the Qt desktop application" ON)
option(PIXELCAPTURE_BUILD_TESTS "Build the automated tests" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# Dependencies are built once, in release. The Debug configuration disables optimisation in our own
# code but links the release runtime so that it can use the same Qt and FFmpeg binaries.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
set(CMAKE_MAP_IMPORTED_CONFIG_DEBUG Release RelWithDebInfo "")

# vcpkg copies the DLLs next to our programs by itself, except for Debug, where it looks for debug
# libraries that this project does not build.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    file(GLOB runtime_dlls CONFIGURE_DEPENDS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/*.dll")
    add_custom_target(runtime_dlls ALL
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${runtime_dlls} "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
        COMMENT "Copying runtime libraries" VERBATIM)
endif()

find_package(FFMPEG REQUIRED)
find_program(FXC_EXECUTABLE fxc REQUIRED
    PATHS "$ENV{WindowsSdkVerBinPath}/x64" "C:/Program Files (x86)/Windows Kits/10/bin/10.0.22621.0/x64")

add_library(pixelcapture_options INTERFACE)
target_compile_options(pixelcapture_options INTERFACE /W4 /permissive- /utf-8 /EHsc /MP /Zc:__cplusplus /wd4100 /wd4324)
target_compile_definitions(pixelcapture_options INTERFACE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A00000C PIXELCAPTURE_VERSION="${PROJECT_VERSION}")
target_link_options(pixelcapture_options INTERFACE $<$<CONFIG:Release>:/OPT:REF /OPT:ICF>)

# ---------------------------------------------------------------- shaders
set(SHADER_SOURCE "${CMAKE_SOURCE_DIR}/src/shaders/pixelcapture.hlsl")
set(SHADER_DIR "${CMAKE_BINARY_DIR}/generated/shaders")
file(MAKE_DIRECTORY "${SHADER_DIR}")
set(SHADER_HEADERS)
foreach(entry VS_Fullscreen VS_Quad PS_Copy PS_ScaleH PS_ScaleV PS_CursorAlpha PS_CursorXor PS_Circle PS_Webcam PS_CameraColor PS_CameraClean PS_CameraLook
              PS_Y PS_UV420 PS_U_V420 PS_Yuv444 PS_Gbr PS_Preview)
    string(SUBSTRING ${entry} 0 2 stage)
    string(TOLOWER ${stage} stage)
    add_custom_command(
        OUTPUT "${SHADER_DIR}/${entry}.h"
        COMMAND "${FXC_EXECUTABLE}" /nologo /O3 /T ${stage}_5_0 /E ${entry} /Vn g_${entry} /Fh "${SHADER_DIR}/${entry}.h" "${SHADER_SOURCE}"
        DEPENDS "${SHADER_SOURCE}"
        COMMENT "Compiling shader ${entry}"
        VERBATIM)
    list(APPEND SHADER_HEADERS "${SHADER_DIR}/${entry}.h")
endforeach()

# ---------------------------------------------------------------- recording engine (no Qt)
add_library(pixelcapture_core STATIC
    src/core/AudioEngine.cpp
    src/core/AudioSource.cpp
    src/core/NoiseReducer.cpp
    src/core/AudioTimeline.cpp
    src/core/CapturePipeline.cpp
    src/core/Common.cpp
    src/core/Compositor.cpp
    src/core/DuplicationSource.cpp
    src/core/EncoderPlan.cpp
    src/core/GraphicsCaptureSource.cpp
    src/core/GraphicsDevice.cpp
    src/core/MediaTools.cpp
    src/core/Muxer.cpp
    src/core/RecordingSession.cpp
    src/core/SessionClock.cpp
    src/core/Sources.cpp
    src/core/SystemStats.cpp
    src/core/Types.cpp
    src/core/VideoEncoder.cpp
    src/core/VirtualCamera.cpp
    src/core/Webcam.cpp
    src/core/WebcamFilter.cpp
    ${SHADER_HEADERS})
target_include_directories(pixelcapture_core SYSTEM PUBLIC ${FFMPEG_INCLUDE_DIRS})
target_include_directories(pixelcapture_core PUBLIC src/core PRIVATE "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(pixelcapture_core
    PUBLIC pixelcapture_options ${FFMPEG_LIBRARIES}
        d3d11 dxgi dxguid windowsapp ole32 oleaut32 avrt pdh psapi dwmapi shcore user32
        mf mfplat mfreadwrite mfuuid windowscodecs propsys)

# ---------------------------------------------------------------- virtual camera
# Other programs load these DLLs, 32-bit programs included, so there is one for each kind and they
# need no runtime libraries. The 32-bit one uses the second compiler that comes with MSVC.
set(CAMERA_SOURCES src/camera/CameraFilter.cpp src/camera/CameraPicture.cpp)
add_library(camera64 MODULE ${CAMERA_SOURCES} src/camera/CameraFilter.def src/camera/CameraFilter.rc)
target_link_libraries(camera64 PRIVATE pixelcapture_options ole32 strmiids user32 gdi32)
set_target_properties(camera64 PROPERTIES OUTPUT_NAME PixelCaptureCamera64 MSVC_RUNTIME_LIBRARY MultiThreaded
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/camera")

get_filename_component(CL_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
find_program(CL32_EXECUTABLE cl REQUIRED NO_DEFAULT_PATH PATHS "${CL_DIR}/../x86")
get_filename_component(MSVC_DIR "${CL_DIR}/../../.." ABSOLUTE)
file(TO_CMAKE_PATH "$ENV{WindowsSdkDir}Lib/$ENV{WindowsSDKLibVersion}" SDK_LIB_DIR)
# add_x86_program(<target> <output> SOURCES ... DEPENDS ... CL ... LINK ...)
function(add_x86_program target output)
    cmake_parse_arguments(ARG "" "" "SOURCES;DEPENDS;CL;LINK" ${ARGN})
    list(TRANSFORM ARG_SOURCES PREPEND "${CMAKE_SOURCE_DIR}/")
    list(TRANSFORM ARG_DEPENDS PREPEND "${CMAKE_SOURCE_DIR}/")
    get_filename_component(directory "${output}" DIRECTORY)
    set(objects "${CMAKE_BINARY_DIR}/x86/${target}")
    file(MAKE_DIRECTORY "${directory}" "${objects}")
    add_custom_command(OUTPUT "${output}"
        COMMAND "${CL32_EXECUTABLE}" /nologo /std:c++20 /EHsc /O2 /MT /W4 /permissive- /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN
            /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C ${ARG_CL} ${ARG_SOURCES} "/Fo${objects}/" "/Fe${output}"
            /link ${ARG_LINK} "/IMPLIB:${objects}/${target}.lib" /OPT:REF /OPT:ICF "/LIBPATH:${MSVC_DIR}/lib/x86" "/LIBPATH:${SDK_LIB_DIR}/um/x86" "/LIBPATH:${SDK_LIB_DIR}/ucrt/x86"
            ole32.lib strmiids.lib user32.lib gdi32.lib
        DEPENDS ${ARG_SOURCES} ${ARG_DEPENDS} COMMENT "Building ${target} (32-bit)" VERBATIM)
    add_custom_target(${target} ALL DEPENDS "${output}")
endfunction()
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/x86/CameraFilter.res"
    COMMAND "${CMAKE_RC_COMPILER}" /nologo /fo "${CMAKE_BINARY_DIR}/x86/CameraFilter.res" "${CMAKE_SOURCE_DIR}/src/camera/CameraFilter.rc"
    DEPENDS src/camera/CameraFilter.rc VERBATIM)
add_custom_target(camera_resource DEPENDS "${CMAKE_BINARY_DIR}/x86/CameraFilter.res")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/x86")
add_x86_program(camera32 "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/camera/PixelCaptureCamera32.dll"
    SOURCES ${CAMERA_SOURCES} DEPENDS src/camera/CameraPicture.h src/camera/CameraShare.h src/camera/CameraFilter.def
    CL /LD LINK "/DEF:${CMAKE_SOURCE_DIR}/src/camera/CameraFilter.def" "${CMAKE_BINARY_DIR}/x86/CameraFilter.res")
add_dependencies(camera32 camera_resource)

add_executable(pixelcapture-cli src/cli/main.cpp resources/cli.manifest)
target_link_libraries(pixelcapture-cli PRIVATE pixelcapture_core)

if(PIXELCAPTURE_BUILD_APP)
    add_subdirectory(src/app)
endif()

if(PIXELCAPTURE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
