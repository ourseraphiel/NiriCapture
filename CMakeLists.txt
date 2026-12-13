cmake_minimum_required(VERSION 3.19)
project(NiriCapture VERSION "0.7.0")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

option(BUILD_TESTING "Build the optional NiriCapture test suite" OFF)
include(CTest)
include(GNUInstallDirs)

set(HYPRCAPTURE_DEFAULT_HELPER_PATH "" CACHE FILEPATH "Optional trusted default path to hyprcapture-ui")
set(HYPRCAPTURE_TRUSTED_BIN_DIRS "" CACHE STRING "Colon-separated extra trusted program directories")

include(cmake/Dependencies.cmake)
include(cmake/OpenCV.cmake)

add_compile_definitions(WLR_USE_UNSTABLE)
if(HYPRCAPTURE_DEFAULT_HELPER_PATH)
  add_compile_definitions(HYPRCAPTURE_DEFAULT_HELPER_PATH="${HYPRCAPTURE_DEFAULT_HELPER_PATH}")
endif()
if(HYPRCAPTURE_TRUSTED_BIN_DIRS)
  add_compile_definitions(HYPRCAPTURE_TRUSTED_BIN_DIRS="${HYPRCAPTURE_TRUSTED_BIN_DIRS}")
endif()
add_compile_options(
  -g
  -Wall
  -Wextra
  -Wno-unused-parameter
  -Wno-unused-value
  -Wno-missing-field-initializers
  -Wno-narrowing
  -Wno-pointer-arith
  --no-gnu-unique
)

include(cmake/Ocr.cmake)
find_package(Threads REQUIRED)
pkg_check_modules(WAYLAND_CLIENT QUIET IMPORTED_TARGET wayland-client)
find_program(WAYLAND_SCANNER wayland-scanner)
include_directories(${OpenCV_INCLUDE_DIRS})

add_executable(hyprcapture-ui
  src/ui/main.cpp
  src/ui/clipboard_utils.cpp
  src/ui/capture_overlay.cpp
  src/ui/capture_output.cpp
  src/ui/scroll_stitcher.cpp
  src/plugin/window_stream.cpp
  src/ui/scroll_capture.cpp
  src/ui/annotation_editor.cpp
  src/ui/pinned_image.cpp
  src/ui/i18n.cpp
  src/ui/remembered_settings.cpp
  src/ui/overlay_paint.cpp
  src/ui/result_thumbnail.cpp
  src/ui/screenshot_notification.cpp
  src/ui/watermark.cpp
  src/shared/config.cpp
  src/shared/process_environment.cpp
  src/shared/protocol.cpp
  src/shared/trusted_path.cpp
)

target_include_directories(hyprcapture-ui PRIVATE src)
target_include_directories(hyprcapture-ui PRIVATE ${GIO_INCLUDE_DIRS})
target_link_directories(hyprcapture-ui PRIVATE ${GIO_LIBRARY_DIRS})
target_link_libraries(hyprcapture-ui PRIVATE ${OpenCV_LIBS} Qt6::Network Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Svg Qt6::DBus LayerShellQt::Interface nlohmann_json::nlohmann_json)
target_link_libraries(hyprcapture-ui PRIVATE ${GIO_LIBRARIES})
target_link_options(hyprcapture-ui PRIVATE -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack)

# niri-side launcher: freezes the focused output with wlr-screencopy, writes a
# private session, and waits for the Qt UI. No Hyprland or plugin sources.
if(WAYLAND_CLIENT_FOUND AND WAYLAND_SCANNER)
  set(NIRICAPTURE_SCREECOPY_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-screencopy-unstable-v1.xml")
  set(NIRICAPTURE_SCREECOPY_HEADER "${CMAKE_CURRENT_BINARY_DIR}/wlr-screencopy-client.h")
  set(NIRICAPTURE_SCREECOPY_CODE "${CMAKE_CURRENT_BINARY_DIR}/wlr-screencopy-protocol.c")
  add_custom_command(
    OUTPUT "${NIRICAPTURE_SCREECOPY_HEADER}"
    COMMAND "${WAYLAND_SCANNER}" client-header "${NIRICAPTURE_SCREECOPY_XML}" "${NIRICAPTURE_SCREECOPY_HEADER}"
    DEPENDS "${NIRICAPTURE_SCREECOPY_XML}"
    VERBATIM)
  add_custom_command(
    OUTPUT "${NIRICAPTURE_SCREECOPY_CODE}"
    COMMAND "${WAYLAND_SCANNER}" private-code "${NIRICAPTURE_SCREECOPY_XML}" "${NIRICAPTURE_SCREECOPY_CODE}"
    DEPENDS "${NIRICAPTURE_SCREECOPY_XML}"
    VERBATIM)
  add_executable(niricapture-launch
    src/launcher/main.cpp
    "${NIRICAPTURE_SCREECOPY_HEADER}"
    "${NIRICAPTURE_SCREECOPY_CODE}"
    src/shared/config.cpp
    src/shared/protocol.cpp)
  set_target_properties(niricapture-launch PROPERTIES AUTOMOC OFF)
  target_include_directories(niricapture-launch PRIVATE src "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(niricapture-launch PRIVATE PkgConfig::WAYLAND_CLIENT nlohmann_json::nlohmann_json)
  target_link_options(niricapture-launch PRIVATE -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack)
  install(TARGETS niricapture-launch RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()


if(BUILD_TESTING)
  # Explicit opt-in nested fixture; the live harness never selects host IPC.
  add_executable(hyprcapture-fullscreen-window-fixture tests/fullscreen_window_fixture.cpp)
  target_link_libraries(hyprcapture-fullscreen-window-fixture PRIVATE Qt6::Widgets)
  find_package(Qt6 REQUIRED COMPONENTS Test)
  add_executable(hyprcapture-annotation-editor-test tests/annotation_editor_test.cpp src/ui/annotation_editor.cpp)
  target_include_directories(hyprcapture-annotation-editor-test PRIVATE src)
  target_link_libraries(hyprcapture-annotation-editor-test PRIVATE Qt6::Widgets Qt6::Test Qt6::Svg)
  add_test(NAME annotation-editor COMMAND hyprcapture-annotation-editor-test)
  set_tests_properties(annotation-editor PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 20)
  add_executable(hyprcapture-i18n-test tests/i18n_test.cpp src/ui/i18n.cpp)
  target_include_directories(hyprcapture-i18n-test PRIVATE src)
  target_link_libraries(hyprcapture-i18n-test PRIVATE Qt6::Core)
  add_test(NAME i18n COMMAND hyprcapture-i18n-test)
  add_executable(hyprcapture-pinned-image-test tests/pinned_image_test.cpp src/ui/pinned_image.cpp src/ui/clipboard_utils.cpp src/shared/process_environment.cpp src/shared/trusted_path.cpp)
  target_include_directories(hyprcapture-pinned-image-test PRIVATE src)
  target_link_libraries(hyprcapture-pinned-image-test PRIVATE Qt6::Widgets LayerShellQt::Interface)
  add_test(NAME pinned-image COMMAND hyprcapture-pinned-image-test)
  set_tests_properties(pinned-image PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 20)
  get_target_property(HYPRCAPTURE_UI_TEST_SOURCES hyprcapture-ui SOURCES)
  list(REMOVE_ITEM HYPRCAPTURE_UI_TEST_SOURCES src/ui/main.cpp)
  add_executable(hyprcapture-in-place-editor-test tests/in_place_editor_test.cpp ${HYPRCAPTURE_UI_TEST_SOURCES})
  set_target_properties(hyprcapture-in-place-editor-test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-ui")
  target_include_directories(hyprcapture-in-place-editor-test PRIVATE src ${GIO_INCLUDE_DIRS})
  target_link_libraries(hyprcapture-in-place-editor-test PRIVATE ${OpenCV_LIBS} Qt6::Test Qt6::Widgets Qt6::Svg Qt6::DBus Qt6::Network LayerShellQt::Interface nlohmann_json::nlohmann_json ${GIO_LIBRARIES})
  add_test(NAME in-place-editor COMMAND hyprcapture-in-place-editor-test)
  set_tests_properties(in-place-editor PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)
  add_executable(hyprcapture-scroll-live-test tests/scroll_capture_live_test.cpp ${HYPRCAPTURE_UI_TEST_SOURCES})
  set_target_properties(hyprcapture-scroll-live-test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-ui")
  target_include_directories(hyprcapture-scroll-live-test PRIVATE src ${GIO_INCLUDE_DIRS})
  target_link_libraries(hyprcapture-scroll-live-test PRIVATE ${OpenCV_LIBS} Qt6::Test Qt6::Widgets Qt6::Svg Qt6::DBus Qt6::Network LayerShellQt::Interface nlohmann_json::nlohmann_json ${GIO_LIBRARIES})
  # Run fullscreen_window_live_test.py manually in a suitable session.
  # It acts on the live desktop.
  add_test(NAME scroll-live COMMAND hyprcapture-scroll-live-test)
  set_tests_properties(scroll-live PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
  # Optional receiver for the isolated GTK touchpad regression; not a UI runtime dependency.
  pkg_check_modules(GTK3 QUIET IMPORTED_TARGET gtk+-3.0)
  if(GTK3_FOUND)
    add_executable(hyprcapture-scroll-gtk-fixture tests/scroll_gtk_fixture.cpp)
    target_link_libraries(hyprcapture-scroll-gtk-fixture PRIVATE PkgConfig::GTK3)
    set_target_properties(hyprcapture-scroll-gtk-fixture PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-ui")
  endif()

  # Ignore inherited PYTHONOPTIMIZE/PYTHONPATH: assertions are part of these tests.
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME build-dependencies COMMAND ${Python3_EXECUTABLE} -E ${CMAKE_CURRENT_SOURCE_DIR}/tests/build_dependencies_test.py)
    set_tests_properties(build-dependencies PROPERTIES TIMEOUT 60)
    add_test(NAME pin-launch COMMAND ${Python3_EXECUTABLE} -E ${CMAKE_CURRENT_SOURCE_DIR}/tests/pin_launch_test.py $<TARGET_FILE:hyprcapture-ui>)
    set_tests_properties(pin-launch PROPERTIES TIMEOUT 20)
  endif()
  add_executable(hyprcapture-scroll-capture-test tests/scroll_capture_test.cpp src/ui/annotation_editor.cpp src/plugin/window_stream.cpp src/shared/config.cpp src/shared/protocol.cpp src/ui/scroll_capture.cpp src/ui/scroll_stitcher.cpp src/ui/clipboard_utils.cpp src/ui/i18n.cpp src/shared/process_environment.cpp src/shared/trusted_path.cpp)
  target_include_directories(hyprcapture-scroll-capture-test PRIVATE src)
  target_link_libraries(hyprcapture-scroll-capture-test PRIVATE ${OpenCV_LIBS} Qt6::Network Qt6::Svg Qt6::Widgets Qt6::Test LayerShellQt::Interface nlohmann_json::nlohmann_json)
  add_test(NAME scroll-capture COMMAND hyprcapture-scroll-capture-test)
  set_tests_properties(scroll-capture PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 20)

  add_executable(hyprcapture-scroll-benchmark tests/scroll_stitcher_benchmark.cpp src/ui/scroll_stitcher.cpp)
  target_include_directories(hyprcapture-scroll-benchmark PRIVATE src)
  target_link_libraries(hyprcapture-scroll-benchmark PRIVATE ${OpenCV_LIBS} Qt6::Gui)
  add_executable(hyprcapture-scroll-stitcher-test tests/scroll_stitcher_test.cpp src/ui/scroll_stitcher.cpp)
  target_include_directories(hyprcapture-scroll-stitcher-test PRIVATE src)
  target_link_libraries(hyprcapture-scroll-stitcher-test PRIVATE ${OpenCV_LIBS} Qt6::Gui)
  add_test(NAME scroll-stitcher COMMAND hyprcapture-scroll-stitcher-test)
  set_tests_properties(scroll-stitcher PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)

  add_executable(hyprcapture-scroll-pacing-test tests/scroll_pacing_test.cpp)
  target_include_directories(hyprcapture-scroll-pacing-test PRIVATE src)
  add_test(NAME scroll-pacing COMMAND hyprcapture-scroll-pacing-test)

  add_executable(hyprcapture-scroll-input-queue-test tests/scroll_input_queue_test.cpp)
  target_include_directories(hyprcapture-scroll-input-queue-test PRIVATE src)
  add_test(NAME scroll-input-queue COMMAND hyprcapture-scroll-input-queue-test)

  add_executable(hyprcapture-scroll-motion-test tests/scroll_motion_test.cpp)
  target_include_directories(hyprcapture-scroll-motion-test PRIVATE src)
  add_test(NAME scroll-motion COMMAND hyprcapture-scroll-motion-test)

  add_executable(hyprcapture-scroll-text-test tests/scroll_text_test.cpp src/ui/scroll_stitcher.cpp)
  target_include_directories(hyprcapture-scroll-text-test PRIVATE src)
  target_link_libraries(hyprcapture-scroll-text-test PRIVATE ${OpenCV_LIBS} Qt6::Gui)
  add_test(NAME scroll-text COMMAND hyprcapture-scroll-text-test)
  set_tests_properties(scroll-text PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

  add_executable(hyprcapture-scroll-tracking-test tests/scroll_tracking_test.cpp src/ui/scroll_stitcher.cpp)
  target_include_directories(hyprcapture-scroll-tracking-test PRIVATE src)
  target_link_libraries(hyprcapture-scroll-tracking-test PRIVATE ${OpenCV_LIBS} Qt6::Gui)
  add_test(NAME scroll-tracking COMMAND hyprcapture-scroll-tracking-test)
  set_tests_properties(scroll-tracking PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

  add_executable(hyprcapture-scroll-sticky-test tests/scroll_sticky_test.cpp src/ui/scroll_stitcher.cpp)
  target_include_directories(hyprcapture-scroll-sticky-test PRIVATE src)
  target_link_libraries(hyprcapture-scroll-sticky-test PRIVATE ${OpenCV_LIBS} Qt6::Gui)
  add_test(NAME scroll-sticky COMMAND hyprcapture-scroll-sticky-test)
  set_tests_properties(scroll-sticky PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
  foreach(fab_case fab fab-stall fab-sidebar fab-translucent)
    add_test(NAME scroll-${fab_case} COMMAND hyprcapture-scroll-sticky-test ${fab_case})
    set_tests_properties(scroll-${fab_case} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  endforeach()

  add_executable(hyprcapture-mapped-image-test tests/mapped_image_test.cpp)
  target_include_directories(hyprcapture-mapped-image-test PRIVATE src)
  target_link_libraries(hyprcapture-mapped-image-test PRIVATE Qt6::Gui)
  add_test(NAME mapped-image COMMAND hyprcapture-mapped-image-test)
  set_tests_properties(mapped-image PROPERTIES TIMEOUT 10)

  add_executable(hyprcapture-material-icon-test tests/material_icon_test.cpp)
  target_include_directories(hyprcapture-material-icon-test PRIVATE src)
  target_link_libraries(hyprcapture-material-icon-test PRIVATE Qt6::Gui Qt6::Svg)
  add_test(NAME material-icon COMMAND hyprcapture-material-icon-test)
  set_tests_properties(material-icon PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 10)

  add_executable(hyprcapture-screenshot-notification-test
    tests/screenshot_notification_test.cpp src/ui/screenshot_notification.cpp src/shared/config.cpp)
  target_include_directories(hyprcapture-screenshot-notification-test PRIVATE src)
  target_link_libraries(hyprcapture-screenshot-notification-test PRIVATE Qt6::Gui)
  target_compile_options(hyprcapture-screenshot-notification-test PRIVATE -UNDEBUG)
  add_test(NAME screenshot-notification COMMAND hyprcapture-screenshot-notification-test)
  set_tests_properties(screenshot-notification PROPERTIES TIMEOUT 10)

  add_executable(hyprcapture-supervised-process-test
    tests/supervised_process_test.cpp
    src/shared/supervised_process.cpp
  )
  target_include_directories(hyprcapture-supervised-process-test PRIVATE src)
  add_test(NAME hyprcapture-supervised-process-test COMMAND hyprcapture-supervised-process-test)
  set_tests_properties(hyprcapture-supervised-process-test PROPERTIES TIMEOUT 10)

  add_executable(hyprcapture-save-action-test tests/save_action_test.cpp src/ui/capture_output.cpp
    src/ui/result_thumbnail.cpp src/ui/screenshot_notification.cpp src/ui/i18n.cpp src/shared/config.cpp
    src/ui/clipboard_utils.cpp src/shared/process_environment.cpp src/shared/trusted_path.cpp)
  target_include_directories(hyprcapture-save-action-test PRIVATE src ${GIO_INCLUDE_DIRS})
  target_link_libraries(hyprcapture-save-action-test PRIVATE
    Qt6::Widgets Qt6::Svg Qt6::DBus LayerShellQt::Interface ${GIO_LIBRARIES})
  target_compile_options(hyprcapture-save-action-test PRIVATE -UNDEBUG)
  add_test(NAME save-action COMMAND hyprcapture-save-action-test)
  set_tests_properties(save-action PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

  add_executable(hyprcapture-thumbnail-style-test tests/thumbnail_style_test.cpp)
  target_include_directories(hyprcapture-thumbnail-style-test PRIVATE src)
  target_link_libraries(hyprcapture-thumbnail-style-test PRIVATE Qt6::Widgets)
  add_test(NAME thumbnail-style COMMAND hyprcapture-thumbnail-style-test)
  set_tests_properties(thumbnail-style PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=;QT_LINUX_ACCESSIBILITY_ALWAYS_ON=0;DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/hyprcapture-tests-no-bus" TIMEOUT 20)

  add_executable(hyprcapture-config-test
    tests/config_test.cpp
    src/shared/config.cpp
    src/shared/protocol.cpp
  )
  target_include_directories(hyprcapture-config-test PRIVATE src)
  target_link_libraries(hyprcapture-config-test PRIVATE nlohmann_json::nlohmann_json)
  add_test(NAME hyprcapture-config-test COMMAND hyprcapture-config-test)

  add_executable(hyprcapture-watermark-test
    tests/watermark_test.cpp
    src/ui/watermark.cpp
    src/shared/config.cpp
  )
  target_include_directories(hyprcapture-watermark-test PRIVATE src)
  target_link_libraries(hyprcapture-watermark-test PRIVATE Qt6::Gui Qt6::Svg)
  add_test(NAME hyprcapture-watermark-test COMMAND hyprcapture-watermark-test)

  add_executable(hyprcapture-security-test
    tests/security_test.cpp
    src/ui/clipboard_utils.cpp
    src/shared/process_environment.cpp
    src/shared/trusted_path.cpp
  )
  target_include_directories(hyprcapture-security-test PRIVATE src)
  target_link_libraries(hyprcapture-security-test PRIVATE Qt6::Core Qt6::Gui)
  add_test(NAME hyprcapture-security-test COMMAND hyprcapture-security-test)

  add_executable(hyprcapture-process-environment-test
    tests/process_environment_test.cpp
    src/shared/process_environment.cpp
  )
  target_include_directories(hyprcapture-process-environment-test PRIVATE src)
  add_test(NAME hyprcapture-process-environment-test COMMAND hyprcapture-process-environment-test)

  add_executable(hyprcapture-overlay-paint-test
    tests/overlay_paint_test.cpp
    src/ui/overlay_paint.cpp
  )
  target_include_directories(hyprcapture-overlay-paint-test PRIVATE src)
  target_link_libraries(hyprcapture-overlay-paint-test PRIVATE Qt6::Gui)
  add_test(NAME hyprcapture-overlay-paint-test COMMAND hyprcapture-overlay-paint-test)

  add_executable(hyprcapture-rgba-transform-test
    tests/rgba_transform_test.cpp
    src/shared/rgba_transform.cpp
  )
  target_include_directories(hyprcapture-rgba-transform-test PRIVATE src)
  add_test(NAME hyprcapture-rgba-transform-test COMMAND hyprcapture-rgba-transform-test)

  add_executable(hyprcapture-trusted-path-test
    tests/trusted_path_test.cpp
    src/shared/trusted_path.cpp
  )
  target_include_directories(hyprcapture-trusted-path-test PRIVATE src)
  add_test(NAME hyprcapture-trusted-path-test COMMAND hyprcapture-trusted-path-test)
  if(Python3_Interpreter_FOUND)
    add_test(NAME hyprcapture-trusted-path-namespace-test COMMAND ${Python3_EXECUTABLE} -E
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/trusted_path_namespace_test.py $<TARGET_FILE:hyprcapture-trusted-path-test>)
    set_tests_properties(hyprcapture-trusted-path-namespace-test PROPERTIES TIMEOUT 20 SKIP_RETURN_CODE 77)
  endif()

  add_executable(hyprcapture-window-stream-test
    tests/window_stream_test.cpp
    src/plugin/window_stream.cpp
  )
  target_include_directories(hyprcapture-window-stream-test PRIVATE src)
  target_compile_options(hyprcapture-window-stream-test PRIVATE -UNDEBUG)
  add_test(NAME hyprcapture-window-stream-test COMMAND hyprcapture-window-stream-test)

endif()

install(TARGETS hyprcapture-ui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# Every annotation editor surface shares the same OCR display/input layer.
add_library(hyprcapture-live-text STATIC src/ui/live_text_layer.cpp src/ui/live_text_layout.cpp
  src/ui/clipboard_utils.cpp src/ui/screenshot_notification.cpp src/ui/i18n.cpp)
target_include_directories(hyprcapture-live-text PUBLIC src)
target_link_libraries(hyprcapture-live-text PUBLIC hyprcapture-ocr Qt6::Widgets Qt6::Svg Threads::Threads)
if(BUILD_TESTING)
  add_executable(hyprcapture-live-text-layout-test tests/live_text_layout_test.cpp src/ui/live_text_layout.cpp)
  target_link_libraries(hyprcapture-live-text-layout-test PRIVATE hyprcapture-ocr Qt6::Widgets Qt6::Test)
  add_executable(hyprcapture-ocr-copy-test tests/ocr_copy_test.cpp src/ui/live_text_layout.cpp)
  target_link_libraries(hyprcapture-ocr-copy-test PRIVATE hyprcapture-ocr Qt6::Widgets Qt6::Test)
  add_test(NAME ocr-copy COMMAND hyprcapture-ocr-copy-test)
  set_tests_properties(ocr-copy PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
  add_test(NAME live-text-layout COMMAND hyprcapture-live-text-layout-test)
  set_tests_properties(live-text-layout PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
get_property(ocr_editor_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(ocr_editor_target IN LISTS ocr_editor_targets)
  get_target_property(ocr_editor_sources ${ocr_editor_target} SOURCES)
  if("src/ui/annotation_editor.cpp" IN_LIST ocr_editor_sources)
    target_link_libraries(${ocr_editor_target} PRIVATE hyprcapture-live-text)
  endif()
endforeach()

