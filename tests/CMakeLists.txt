add_executable(unit_tests unit_tests.cpp ${CMAKE_SOURCE_DIR}/src/camera/CameraPicture.cpp TestKit.h ${CMAKE_SOURCE_DIR}/resources/cli.manifest)
target_link_libraries(unit_tests PRIVATE pixelcapture_core gdi32)
# One CTest entry per case, so `ctest -j` runs them side by side.
file(STRINGS unit_tests.cpp TEST_LINES REGEX "^TEST\\(")
foreach(line IN LISTS TEST_LINES)
    string(REGEX REPLACE "^TEST\\(([a-z0-9_]+)\\).*" "\\1" name "${line}")
    add_test(NAME unit.${name} COMMAND unit_tests ${name})
endforeach()
set_tests_properties(unit.precise_timer_hits_240_fps_grid unit.system_statistics_are_measured PROPERTIES RUN_SERIAL ON)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS unit_tests.cpp)

# Records the real screen, so it only runs on request: scripts/live-tests.ps1
add_executable(live_tests live_tests.cpp TestKit.h ${CMAKE_SOURCE_DIR}/resources/cli.manifest)
target_link_libraries(live_tests PRIVATE pixelcapture_core winmm)

# Opens the virtual camera the way other programs do, as a 64-bit and as a 32-bit program.
add_executable(camera_client camera_client.cpp)
target_link_libraries(camera_client PRIVATE pixelcapture_options ole32 oleaut32 strmiids)
add_x86_program(camera_client32 "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/camera_client32.exe" SOURCES tests/camera_client.cpp LINK oleaut32.lib)
