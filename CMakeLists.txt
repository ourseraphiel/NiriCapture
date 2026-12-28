cmake_minimum_required(VERSION 3.19)
project(NiriCapture VERSION "0.8.1")

# Keep archived directories world-readable/traversable regardless of umask.
set(CMAKE_INSTALL_DEFAULT_DIRECTORY_PERMISSIONS
  OWNER_READ OWNER_WRITE OWNER_EXECUTE
  GROUP_READ GROUP_EXECUTE
  WORLD_READ WORLD_EXECUTE)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

option(BUILD_TESTING "Build the optional NiriCapture test suite" OFF)
include(CTest)
include(GNUInstallDirs)

set(HYPRCAPTURE_TRUSTED_BIN_DIRS "" CACHE STRING "Deprecated alias for NIRICAPTURE_TRUSTED_BIN_DIRS")
set(NIRICAPTURE_TRUSTED_BIN_DIRS "" CACHE STRING "Colon-separated extra trusted program directories")
if(HYPRCAPTURE_TRUSTED_BIN_DIRS)
  message(DEPRECATION "HYPRCAPTURE_TRUSTED_BIN_DIRS is deprecated; use NIRICAPTURE_TRUSTED_BIN_DIRS instead")
  if(NIRICAPTURE_TRUSTED_BIN_DIRS)
    if(NOT NIRICAPTURE_TRUSTED_BIN_DIRS STREQUAL HYPRCAPTURE_TRUSTED_BIN_DIRS)
      message(WARNING "Both NIRICAPTURE_TRUSTED_BIN_DIRS and deprecated HYPRCAPTURE_TRUSTED_BIN_DIRS are set; using NIRICAPTURE_TRUSTED_BIN_DIRS")
    endif()
  else()
    set(NIRICAPTURE_TRUSTED_BIN_DIRS "${HYPRCAPTURE_TRUSTED_BIN_DIRS}" CACHE STRING
      "Colon-separated extra trusted program directories" FORCE)
  endif()
endif()

include(cmake/Dependencies.cmake)

add_compile_definitions(WLR_USE_UNSTABLE)
if(NIRICAPTURE_TRUSTED_BIN_DIRS)
  add_compile_definitions(NIRICAPTURE_TRUSTED_BIN_DIRS="${NIRICAPTURE_TRUSTED_BIN_DIRS}")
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

add_executable(hyprcapture-ui
  src/ui/main.cpp
  src/ui/clipboard_utils.cpp
  src/ui/capture_overlay.cpp
  src/ui/capture_output.cpp
  src/ui/annotation_editor.cpp
  src/ui/pinned_image.cpp
  src/ui/i18n.cpp
  src/ui/settings_paths.cpp
  src/ui/overlay_paint.cpp
  src/ui/result_thumbnail.cpp
  src/ui/screenshot_notification.cpp
  src/ui/watermark.cpp
  src/shared/config.cpp
  src/shared/process_environment.cpp
  src/shared/protocol.cpp
  src/shared/trusted_path.cpp
)

# Keep the internal target name for upstream/test compatibility; only the
# installed executable is renamed for the niri fork.
set_target_properties(hyprcapture-ui PROPERTIES OUTPUT_NAME niricapture-ui)

target_include_directories(hyprcapture-ui PRIVATE src)
target_include_directories(hyprcapture-ui PRIVATE ${GIO_INCLUDE_DIRS})
target_link_directories(hyprcapture-ui PRIVATE ${GIO_LIBRARY_DIRS})
target_link_libraries(hyprcapture-ui PRIVATE Qt6::Network Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Svg Qt6::DBus LayerShellQt::Interface nlohmann_json::nlohmann_json)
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
  add_executable(hyprcapture-annotation-editor-test tests/annotation_editor_test.cpp src/ui/annotation_editor.cpp src/ui/settings_paths.cpp src/shared/config.cpp)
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
  # A desktop platform theme repaints the whole pin asynchronously, which the damage checks would see.
  set_tests_properties(pinned-image PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=" TIMEOUT 20)
  get_target_property(HYPRCAPTURE_UI_TEST_SOURCES hyprcapture-ui SOURCES)
  list(REMOVE_ITEM HYPRCAPTURE_UI_TEST_SOURCES src/ui/main.cpp)
  add_executable(hyprcapture-in-place-editor-test tests/in_place_editor_test.cpp ${HYPRCAPTURE_UI_TEST_SOURCES})
  set_target_properties(hyprcapture-in-place-editor-test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-ui")
  target_include_directories(hyprcapture-in-place-editor-test PRIVATE src ${GIO_INCLUDE_DIRS})
  target_link_libraries(hyprcapture-in-place-editor-test PRIVATE Qt6::Test Qt6::Widgets Qt6::Svg Qt6::DBus Qt6::Network LayerShellQt::Interface nlohmann_json::nlohmann_json ${GIO_LIBRARIES})
  add_test(NAME in-place-editor COMMAND hyprcapture-in-place-editor-test)
  set_tests_properties(in-place-editor PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)
  # Ignore inherited PYTHONOPTIMIZE/PYTHONPATH: assertions are part of these tests.
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME build-dependencies COMMAND ${Python3_EXECUTABLE} -E ${CMAKE_CURRENT_SOURCE_DIR}/tests/build_dependencies_test.py)
    set_tests_properties(build-dependencies PROPERTIES TIMEOUT 60)
    add_test(NAME pin-launch COMMAND ${Python3_EXECUTABLE} -E ${CMAKE_CURRENT_SOURCE_DIR}/tests/pin_launch_test.py $<TARGET_FILE:hyprcapture-ui>)
    set_tests_properties(pin-launch PROPERTIES TIMEOUT 20)
    add_test(NAME session-file COMMAND ${Python3_EXECUTABLE} -E ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_file_test.py $<TARGET_FILE:hyprcapture-ui>)
    set_tests_properties(session-file PROPERTIES TIMEOUT 30)
    add_test(NAME thumbnail-cleanup COMMAND ${Python3_EXECUTABLE} -E ${CMAKE_CURRENT_SOURCE_DIR}/tests/thumbnail_cleanup_test.py $<TARGET_FILE:hyprcapture-ui>)
    set_tests_properties(thumbnail-cleanup PROPERTIES TIMEOUT 40)
    if(TARGET niricapture-launch)
      add_test(NAME launcher-niri-query COMMAND ${Python3_EXECUTABLE} -E ${CMAKE_CURRENT_SOURCE_DIR}/tests/launcher_niri_query_test.py $<TARGET_FILE:niricapture-launch>)
      set_tests_properties(launcher-niri-query PROPERTIES TIMEOUT 60)
      add_test(NAME launcher-robustness COMMAND ${Python3_EXECUTABLE} -E ${CMAKE_CURRENT_SOURCE_DIR}/tests/launcher_robustness_test.py $<TARGET_FILE:niricapture-launch> $<TARGET_FILE:hyprcapture-ui>)
      set_tests_properties(launcher-robustness PROPERTIES TIMEOUT 120)
      add_test(NAME launcher-signals COMMAND ${Python3_EXECUTABLE} -E ${CMAKE_CURRENT_SOURCE_DIR}/tests/launcher_signal_test.py $<TARGET_FILE:niricapture-launch>)
      set_tests_properties(launcher-signals PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77 RESOURCE_LOCK niricapture-session)
      add_test(NAME launcher-config COMMAND ${Python3_EXECUTABLE} -E ${CMAKE_CURRENT_SOURCE_DIR}/tests/launcher_config_test.py $<TARGET_FILE:niricapture-launch>)
      set_tests_properties(launcher-config PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77 RESOURCE_LOCK niricapture-session)
      add_test(NAME launcher-discovery COMMAND ${Python3_EXECUTABLE} -E ${CMAKE_CURRENT_SOURCE_DIR}/tests/launcher_discovery_test.py $<TARGET_FILE:niricapture-launch> $<TARGET_FILE:hyprcapture-ui>)
      set_tests_properties(launcher-discovery PROPERTIES TIMEOUT 10)
    endif()
  endif()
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

  add_executable(hyprcapture-thumbnail-portal-test tests/thumbnail_portal_test.cpp src/ui/capture_output.cpp
    src/ui/result_thumbnail.cpp src/ui/screenshot_notification.cpp src/ui/i18n.cpp src/shared/config.cpp
    src/ui/clipboard_utils.cpp src/shared/process_environment.cpp src/shared/trusted_path.cpp)
  target_include_directories(hyprcapture-thumbnail-portal-test PRIVATE src ${GIO_INCLUDE_DIRS})
  target_link_libraries(hyprcapture-thumbnail-portal-test PRIVATE
    Qt6::Widgets Qt6::Svg Qt6::DBus LayerShellQt::Interface ${GIO_LIBRARIES})
  add_test(NAME thumbnail-portal COMMAND hyprcapture-thumbnail-portal-test)
  set_tests_properties(thumbnail-portal PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=;LC_ALL=C;NIRICAPTURE_LANGUAGE=en" TIMEOUT 30 SKIP_RETURN_CODE 77)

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

  add_executable(hyprcapture-clipboard-restore-test
    tests/clipboard_restore_test.cpp
    src/ui/clipboard_utils.cpp
    src/shared/process_environment.cpp
    src/shared/trusted_path.cpp
  )
  target_include_directories(hyprcapture-clipboard-restore-test PRIVATE src)
  target_link_libraries(hyprcapture-clipboard-restore-test PRIVATE Qt6::Core Qt6::Gui)
  add_test(NAME clipboard-restore COMMAND hyprcapture-clipboard-restore-test)
  set_tests_properties(clipboard-restore PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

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


endif()

install(TARGETS hyprcapture-ui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES LICENSE examples/config.ini DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/niricapture)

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

# Release archive: `cmake --build <build-dir> --target package`.
set(CPACK_PACKAGE_NAME "NiriCapture")
set(CPACK_PACKAGE_VENDOR "NiriCapture contributors")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
  "Screenshot capture and annotation for the niri Wayland compositor")
set(CPACK_PACKAGE_DESCRIPTION
  "NiriCapture is a fork of HyprCapture adapted from Hyprland to niri. The archive contains the launcher, Qt overlay/editor, OCR helper, GPL license and example configuration.")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/ourseraphiel/NiriCapture")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_GENERATOR "TGZ")
set(CPACK_PACKAGE_FILE_NAME "niricapture-${PROJECT_VERSION}-linux-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
set(CPACK_STRIP_FILES TRUE)
set(CPACK_PACKAGE_CHECKSUM "SHA256")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/package")
include(CPack)

