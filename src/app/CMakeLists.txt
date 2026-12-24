find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)

qt_add_executable(PixelCapture WIN32
    main.cpp
    AppSettings.cpp AppSettings.h
    Controller.cpp Controller.h
    HistoryStore.cpp HistoryStore.h
    Hotkeys.cpp Hotkeys.h
    MainWindow.cpp MainWindow.h
    Overlays.cpp Overlays.h
    RecorderPage.cpp RecorderPage.h
    RecordingsPage.cpp RecordingsPage.h
    SettingsPage.cpp SettingsPage.h
    Theme.cpp Theme.h
    VolumeControl.cpp VolumeControl.h
    Widgets.cpp Widgets.h
    app.rc
    app.manifest)
set_target_properties(PixelCapture PROPERTIES AUTOMOC ON)
qt_add_resources(PixelCapture "images" PREFIX "/" BASE "${CMAKE_SOURCE_DIR}/resources" FILES
    "${CMAKE_SOURCE_DIR}/resources/pixelcapture.ico"
    "${CMAKE_SOURCE_DIR}/resources/chevron-down.png"
    "${CMAKE_SOURCE_DIR}/resources/chevron-down@2x.png")
target_link_libraries(PixelCapture PRIVATE pixelcapture_core Qt6::Core Qt6::Gui Qt6::Widgets shell32)
target_compile_definitions(PixelCapture PRIVATE QT_NO_CAST_FROM_ASCII QT_NO_KEYWORDS)

# Run from the build tree: copy the platform plugins next to the executable.
get_target_property(QT_CORE_DLL Qt6::Core IMPORTED_LOCATION_RELEASE)
get_filename_component(QT_ROOT "${QT_CORE_DLL}/../.." ABSOLUTE)
add_custom_command(TARGET PixelCapture POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:PixelCapture>/platforms" "$<TARGET_FILE_DIR:PixelCapture>/imageformats"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${QT_ROOT}/Qt6/plugins/platforms/qwindows.dll" "$<TARGET_FILE_DIR:PixelCapture>/platforms"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${QT_ROOT}/Qt6/plugins/imageformats/qico.dll" "${QT_ROOT}/Qt6/plugins/imageformats/qjpeg.dll" "$<TARGET_FILE_DIR:PixelCapture>/imageformats"
    VERBATIM)
