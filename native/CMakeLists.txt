cmake_minimum_required(VERSION 3.24)
project(VoiceChangerNative LANGUAGES C CXX)
if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Windows x64 MSVC required")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
option(VC_GUI "Build EUI-NEO desktop client" ON)
include(cmake/Dependencies.cmake)
add_compile_options(/utf-8)
if(VC_GUI)
    set(EUI_DEPS_MODE bundled CACHE STRING "" FORCE)
    set(EUI_ENABLE_MARKDOWN OFF CACHE BOOL "" FORCE)
    set(EUI_ENABLE_MODULES OFF CACHE BOOL "" FORCE)
    set(EUI_RENDER_BACKEND opengl CACHE STRING "" FORCE)
    set(EUI_WINDOW_BACKEND glfw CACHE STRING "" FORCE)
    set(FETCHCONTENT_FULLY_DISCONNECTED ON)
    add_subdirectory("${EUI_SOURCE}" eui EXCLUDE_FROM_ALL)
    # EUI's optional player defines a second, incompatible miniaudio implementation.
    get_target_property(eui_files eui_neo SOURCES)
    list(FILTER eui_files EXCLUDE REGEX "core/audio/audio[.]cpp$")
    # Build local variants of two implementation details in this pinned EUI
    # revision. Never rewrite the dependency cache or change other consumers.
    function(vc_image_policy unit original replacement)
        set(source "${EUI_SOURCE}/core/render/${unit}.cpp")
        file(READ "${source}" content)
        string(REPLACE "${original}" "${replacement}" compact "${content}")
        if(content STREQUAL compact)
            message(FATAL_ERROR "Review the native ${unit} policy for this EUI version")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
        set(output "${CMAKE_CURRENT_BINARY_DIR}/native_${unit}.cpp")
        file(CONFIGURE OUTPUT "${output}" CONTENT "${compact}" @ONLY)
        list(FILTER eui_files EXCLUDE REGEX "core/render/${unit}[.]cpp$")
        list(APPEND eui_files "${output}")
        set(eui_files "${eui_files}" PARENT_SCOPE)
    endfunction()
    # Largest SVG is 50 logical pixels. Avoid a 1 MiB bitmap for each icon.
    vc_image_policy(image_source "kSvgRasterSize = 512;" "kSvgRasterSize = 128;")
    # Capacity-one streams are single-frame WIC covers submitted before
    # binding. After upload there is no animation to drive while idle.
    vc_image_policy(image "gifFrameCount_ > 1 || stream_ != nullptr"
        "gifFrameCount_ > 1 || (stream_ && (stream_->capacity() != 1 || stream_->hasPendingFrame()))")
    set_property(TARGET eui_neo PROPERTY SOURCES "${eui_files}")
    target_compile_options(eui_neo PRIVATE /GS)
endif()

add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
add_library(vc_audio STATIC src/engine.cpp src/processing.cpp)
target_include_directories(vc_audio PUBLIC src)
add_library(vc_backend STATIC src/backend.cpp)
set_property(SOURCE src/backend.cpp src/wav.cpp APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/wav_header.hpp")
target_include_directories(vc_backend PUBLIC src "${VC_DEPS}/json")
target_link_libraries(vc_backend PRIVATE winhttp crypt32)
add_library(vc_devices STATIC src/devices.cpp)
target_include_directories(vc_devices PUBLIC src "${VC_DEPS}/miniaudio")
target_link_libraries(vc_devices PUBLIC vc_audio PRIVATE ole32 uuid winmm avrt powrprof)
add_library(vc_session STATIC src/session.cpp src/wav.cpp)
target_link_libraries(vc_session PUBLIC vc_devices vc_backend)
add_library(vc_preferences STATIC src/preferences.cpp)
target_link_libraries(vc_preferences PUBLIC vc_session)
set_property(SOURCE src/preferences.cpp src/gui.cpp tests/preferences_test.cpp tests/render_test.cpp APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/preferences.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/session.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/backend.hpp")
add_executable(vc-native src/main.cpp)
target_link_libraries(vc-native PRIVATE vc_session)
# Keep local API revisions visible to Ninja even where the localized MSVC
# /showIncludes prefix is lost through code-page translation.
set_source_files_properties(src/main.cpp src/gui.cpp src/session.cpp src/backend.cpp
    src/devices.cpp src/engine.cpp src/wav.cpp tests/backend_test.cpp
    tests/devices_test.cpp tests/engine_test.cpp tests/realtime_test.cpp PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/backend.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/engine.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/devices.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/session.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/wav.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/ma_config.hpp")
set_property(SOURCE src/main.cpp src/gui.cpp src/session.cpp src/devices.cpp src/engine.cpp
    src/processing.cpp src/preferences.cpp tests/preferences_test.cpp tests/render_test.cpp
    tests/devices_test.cpp tests/engine_test.cpp tests/realtime_test.cpp APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/processing.hpp")
if(VC_GUI)
    enable_language(RC)
    # GLFW registers the window class using the named GLFW_ICON resource.
    set(brand_rc "${CMAKE_CURRENT_BINARY_DIR}/brand.rc")
    configure_file(src/brand.rc.in "${brand_rc}" @ONLY)
    set_property(SOURCE "${brand_rc}" PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/../public/favicon.ico"
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/voice-changer.png")
    add_library(vc_tray STATIC src/tray.cpp)
    target_include_directories(vc_tray PUBLIC src)
    target_link_libraries(vc_tray PRIVATE user32 shell32 gdi32 comctl32 advapi32)
    set_property(SOURCE src/tray.cpp src/gui.cpp tests/tray_test.cpp tests/render_test.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/tray.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/locale.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/palette.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/tray_dialog.hpp")
    set_property(SOURCE src/tray.cpp src/gui.cpp src/preferences.cpp tests/tray_test.cpp tests/preferences_test.cpp tests/render_test.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/close_action.hpp")
    add_library(vc_hotkeys STATIC src/hotkeys.cpp)
    target_include_directories(vc_hotkeys PUBLIC src PRIVATE "${VC_DEPS}/json")
    target_link_libraries(vc_hotkeys PRIVATE user32 gdi32)
    add_library(vc_recorder STATIC src/recorder.cpp)
    target_include_directories(vc_recorder PUBLIC src)
    set_property(SOURCE src/recorder.cpp tests/recorder_test.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/recorder.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/wav_header.hpp")
    set_property(SOURCE src/hotkeys.cpp tests/hotkeys_test.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/hotkeys.hpp")
    set_property(SOURCE src/gui.cpp tests/render_test.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/server_ui.inc;${CMAKE_CURRENT_SOURCE_DIR}/src/overlay_ui.inc;${CMAKE_CURRENT_SOURCE_DIR}/src/live_ui.inc;${CMAKE_CURRENT_SOURCE_DIR}/src/hotkeys.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/recorder.hpp")
    set_property(SOURCE src/gui.cpp tests/render_test.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/locale.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/library_ui.inc;${CMAKE_CURRENT_SOURCE_DIR}/src/audio_ui.inc;${CMAKE_CURRENT_SOURCE_DIR}/src/inference_ui.inc")
    add_library(vc_cover STATIC src/cover.cpp)
    target_link_libraries(vc_cover PUBLIC vc_backend PRIVATE eui::neo windowscodecs ole32 winhttp)
    set_property(SOURCE src/gui.cpp tests/render_test.cpp src/cover.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/cover.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/backend.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/engine.hpp")
    get_property(eui_main GLOBAL PROPERTY EUI_NEO_APP_MAIN_SOURCE)
    # Keep license texts available when the EXE is moved out of the checkout.
    set(glfw_notice "${EUI_SOURCE}/3rd/glfw/LICENSE.md")
    set(project_notice "${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE")
    set(audio_header "${VC_DEPS}/miniaudio/miniaudio.h")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${project_notice}" "${EUI_SOURCE}/LICENSE" "${audio_header}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${glfw_notice}")
    file(READ "${glfw_notice}" GLFW_LICENSE)
    file(READ "${project_notice}" PROJECT_LICENSE)
    file(READ "${EUI_SOURCE}/LICENSE" EUI_LICENSE)
    file(READ "${audio_header}" audio_source)
    string(FIND "${audio_source}" "This software is available as a choice of the following licenses" audio_start REVERSE)
    if(audio_start LESS 0)
        message(FATAL_ERROR "Review miniaudio license section")
    endif()
    string(SUBSTRING "${audio_source}" ${audio_start} -1 AUDIO_LICENSE)
    string(REGEX REPLACE "[*]/[ \r\n]*$" "" AUDIO_LICENSE "${AUDIO_LICENSE}")
    configure_file(cmake/notices.hpp.in notices.hpp @ONLY)
    string(FIND "${PROJECT_LICENSE}" "Permission is hereby granted" mit_start)
    string(FIND "${PROJECT_LICENSE}" "SOFTWARE." mit_end)
    if(mit_start LESS 0 OR mit_end LESS mit_start)
        message(FATAL_ERROR "Review MIT license text before packaging")
    endif()
    math(EXPR mit_length "${mit_end} + 9 - ${mit_start}")
    string(SUBSTRING "${PROJECT_LICENSE}" ${mit_start} ${mit_length} mit_terms)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/THIRD-PARTY-NOTICES.txt"
        "EUI-NEO\n${EUI_LICENSE}\n\nGLFW\n${GLFW_LICENSE}\n\nminiaudio\n${AUDIO_LICENSE}\n\n"
        "nlohmann/json\nMIT License\nCopyright (c) 2013 - 2025 Niels Lohmann <https://nlohmann.me>\n\n${mit_terms}\n")
    set_property(SOURCE src/gui.cpp tests/render_test.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_BINARY_DIR}/notices.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/about_ui.inc;${CMAKE_CURRENT_SOURCE_DIR}/src/product.hpp")
    add_executable(VoiceChangerNative WIN32 "${brand_rc}" src/gui.cpp "${eui_main}")
    target_compile_definitions(VoiceChangerNative PRIVATE EUI_APP_RUNNER_LIBRARY)
    set_property(SOURCE src/gui.cpp src/tray.cpp tests/render_test.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/desktop.hpp")
    target_include_directories(VoiceChangerNative PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(VoiceChangerNative PRIVATE vc_preferences vc_cover vc_recorder vc_hotkeys vc_tray eui::neo comdlg32 advapi32)
    target_link_options(VoiceChangerNative PRIVATE /ENTRY:mainCRTStartup)
    option(VC_RENDER_TEST "Build opt-in EUI framebuffer test, excluded from the product" OFF)
    if(VC_RENDER_TEST)
        # The pinned GLFW backend creates a hidden window. Leave it hidden
        # throughout the test, including the first presentation.
        file(READ "${eui_main}" fixture_source)
        if(NOT fixture_source MATCHES "windowRequest.visible = false;" OR NOT fixture_source MATCHES "glfwShowWindow")
            message(FATAL_ERROR "Review the offscreen fixture for this EUI version")
        endif()
        string(REPLACE "glfwShowWindow(" "(void)(" fixture_source "${fixture_source}")
        string(REPLACE "glfwFocusWindow(" "(void)(" fixture_source "${fixture_source}")
        file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/offscreen_main.cpp" CONTENT "${fixture_source}" @ONLY)
        add_executable(render_test "${brand_rc}" tests/render_test.cpp "${CMAKE_CURRENT_BINARY_DIR}/offscreen_main.cpp")
        target_compile_definitions(render_test PRIVATE VC_RENDER_FIXTURE)
        target_include_directories(render_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
        target_link_libraries(render_test PRIVATE vc_preferences vc_cover vc_recorder vc_hotkeys vc_tray eui::neo comdlg32 advapi32)
        set_property(SOURCE tests/render_test.cpp APPEND PROPERTY OBJECT_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/src/gui.cpp;${CMAKE_CURRENT_SOURCE_DIR}/src/session.hpp")
    endif()
endif()

include(CTest)
if(BUILD_TESTING)
    if(VC_GUI)
        add_test(NAME client_self_check COMMAND VoiceChangerNative --self-test)
        add_executable(shared_window_test tests/shared_window_test.cpp)
        target_link_libraries(shared_window_test PRIVATE vc_preferences vc_recorder)
        set_property(SOURCE tests/shared_window_test.cpp APPEND PROPERTY OBJECT_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/src/desktop.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/preferences.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/recorder.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/session.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/backend.hpp")
        add_test(NAME shared_window COMMAND shared_window_test)
        foreach(part recorder hotkeys tray)
            add_executable(${part}_test tests/${part}_test.cpp)
            target_link_libraries(${part}_test PRIVATE vc_${part})
            target_include_directories(${part}_test PRIVATE "${VC_DEPS}/json")
            target_compile_options(${part}_test PRIVATE /UNDEBUG)
            add_test(NAME ${part} COMMAND ${part}_test)
        endforeach()
        target_sources(tray_test PRIVATE "${brand_rc}")
    endif()
    add_executable(preferences_test tests/preferences_test.cpp)
    target_link_libraries(preferences_test PRIVATE vc_preferences)
    add_test(NAME preferences COMMAND preferences_test)
    # Exercise the production session with real-time virtual callbacks only.
    add_executable(realtime_test tests/realtime_test.cpp src/session.cpp src/wav.cpp)
    target_include_directories(realtime_test PRIVATE "${VC_DEPS}/miniaudio")
    target_compile_definitions(realtime_test PRIVATE MA_NO_DEVICE_IO)
    target_link_libraries(realtime_test PRIVATE vc_audio vc_backend)
    add_executable(engine_test tests/engine_test.cpp)
    target_link_libraries(engine_test PRIVATE vc_audio)
    add_test(NAME audio_engine COMMAND engine_test)
    add_executable(devices_test tests/devices_test.cpp src/devices.cpp)
    target_compile_definitions(devices_test PRIVATE VC_MOCK_DEVICES)
    target_include_directories(devices_test PRIVATE src "${VC_DEPS}/miniaudio")
    target_link_libraries(devices_test PRIVATE ole32 uuid winmm avrt)
    add_test(NAME device_recovery COMMAND devices_test)
    add_executable(backend_test tests/backend_test.cpp)
    target_link_libraries(backend_test PRIVATE vc_backend)
    foreach(test_target engine_test devices_test backend_test)
        target_compile_options(${test_target} PRIVATE /UNDEBUG)
    endforeach()
    find_package(Python3 3.10 COMPONENTS Interpreter REQUIRED)
    add_test(NAME live_switch COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/live_switch_fixture.py" $<TARGET_FILE:realtime_test>)
    set_tests_properties(live_switch PROPERTIES TIMEOUT 120)
    add_test(NAME live_backlog COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/lag_fixture.py" $<TARGET_FILE:realtime_test>)
    set_tests_properties(live_backlog PROPERTIES TIMEOUT 90)
    add_test(NAME binary COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/binary_fixture.py" $<TARGET_FILE:backend_test>
        $<TARGET_FILE:realtime_test> $<TARGET_FILE:vc-native>)
    set_tests_properties(binary PROPERTIES TIMEOUT 60)
    add_test(NAME shared COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/shared_fixture.py" $<TARGET_FILE:vc-native> $<TARGET_FILE:realtime_test>)
    set_tests_properties(shared PROPERTIES TIMEOUT 120)
    foreach(name backend session)
        if(name STREQUAL "backend")
            set(program backend_test)
        else()
            set(program vc-native)
        endif()
        add_test(NAME ${name} COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/${name}_fixture.py" $<TARGET_FILE:${program}>)
        set_tests_properties(${name} PROPERTIES TIMEOUT 120)
    endforeach()
endif()
