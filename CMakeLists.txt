cmake_minimum_required(VERSION 3.21)

project(easy-vulkan-qemu-launcher VERSION 0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Network Test)

set(LAUNCHER_CORE_SOURCES
    src/launcher_config.cpp
    src/overlay_manager.cpp
    src/qemu_process_controller.cpp
)

add_library(qemu-manager-core STATIC
    ${LAUNCHER_CORE_SOURCES}
    src/launcher_config.h
    src/overlay_manager.h
    src/qemu_process_controller.h
    src/vm_profile.cpp
    src/vm_profile.h
    src/vm_session.cpp
    src/vm_session.h
    src/clipboard_channel.cpp
    src/clipboard_channel.h
    src/qmp_client.cpp
    src/qmp_client.h
    src/gpu_engine_sampler.h
    src/gpu_engine_sampler.cpp
    src/vulkan_guest_probe.h
    src/vulkan_guest_probe.cpp
    src/runtime_check.h
    src/runtime_check.cpp
    src/vm_diagnostics.h
    src/vm_diagnostics.cpp
)
target_include_directories(qemu-manager-core PUBLIC src)
target_link_libraries(qemu-manager-core PUBLIC Qt6::Network)
if(WIN32)
    target_link_libraries(qemu-manager-core PRIVATE iphlpapi ws2_32)
    add_executable(workbench-clipboard EXCLUDE_FROM_ALL guest/clipboard/clipboard.cpp)
    target_link_libraries(workbench-clipboard PRIVATE ws2_32 user32)
    set_target_properties(workbench-clipboard PROPERTIES OUTPUT_NAME Clipboard)
    if(MINGW)
        target_link_options(workbench-clipboard PRIVATE -static -s)
    endif()
endif()

option(EASY_VULKAN_QEMU_BUILD_WEB "Build the Linux Workbench web agent" OFF)
if(EASY_VULKAN_QEMU_BUILD_WEB)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "The Workbench web agent currently supports Linux hosts.")
    endif()
    add_executable(qemu-workbench-agent src/web_workbench_agent.cpp)
    target_link_libraries(qemu-workbench-agent PRIVATE qemu-manager-core)
    install(TARGETS qemu-workbench-agent RUNTIME DESTINATION .)
    install(FILES
        web/cli.mjs web/server.mjs web/agent.mjs web/lan-cli.mjs web/lan.mjs
        web/package.json web/package-lock.json
        DESTINATION web)
    install(DIRECTORY web/public DESTINATION web)
endif()

add_library(qemu-workbench-ui STATIC
    src/main_window.cpp
    src/main_window.h
    src/vm_settings_dialog.cpp
    src/vm_settings_dialog.h
    src/vm_console.cpp
    src/vm_console.h
    src/win_frame_reader.cpp
    src/win_frame_reader.h
    src/win_gpu_view.cpp
    src/win_gpu_view.h
    src/h264_recorder.cpp
    src/h264_recorder.h
    src/diagnostics_page.cpp
    src/diagnostics_page.h
)
target_link_libraries(qemu-workbench-ui PUBLIC qemu-manager-core Qt6::Widgets)
if(WIN32)
    target_link_libraries(qemu-workbench-ui PRIVATE d3d11 dxgi dxguid)
endif()

add_executable(qemu-vulkan-launcher WIN32 src/main.cpp)
target_link_libraries(qemu-vulkan-launcher PRIVATE qemu-workbench-ui)
install(TARGETS qemu-vulkan-launcher RUNTIME DESTINATION .)
install(FILES guest/vulkan-probe/vk-readback.c guest/vulkan-probe/vk-readback.comp
        DESTINATION guest/vulkan-probe)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    install(PROGRAMS scripts/vgpu3d/workbench-vgpu3d.py scripts/vgpu3d/run-in-runtime
            DESTINATION scripts/vgpu3d)
    install(PROGRAMS scripts/vgpu3d/runtime-bin/qemu-system-x86_64 scripts/vgpu3d/runtime-bin/qemu-img
            DESTINATION scripts/vgpu3d/runtime-bin)
    install(DIRECTORY guest/vgpu3d/ DESTINATION guest/vgpu3d)
endif()

include(CTest)
option(EASY_VULKAN_QEMU_BUILD_VIDEO "Build the optional video pipeline and tests" OFF)
if(EASY_VULKAN_QEMU_BUILD_VIDEO)
    add_subdirectory(video)
endif()

if(BUILD_TESTING)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME vgpu3d_backend_cli COMMAND Python3::Interpreter -B
                     ${CMAKE_CURRENT_SOURCE_DIR}/scripts/vgpu3d/test_workbench_vgpu3d.py)
        endif()
    endif()
    add_executable(qemu-vm-profile-tests tests/vm_profile_tests.cpp)
    target_link_libraries(qemu-vm-profile-tests PRIVATE qemu-manager-core Qt6::Test)
    add_test(NAME qemu-vm-profile-tests COMMAND qemu-vm-profile-tests)

    add_executable(qemu-launcher-core-tests tests/core_tests.cpp)
    target_link_libraries(qemu-launcher-core-tests PRIVATE qemu-manager-core Qt6::Test)
    add_test(NAME qemu-launcher-core-tests COMMAND qemu-launcher-core-tests)

    add_executable(qemu-qmp-tests tests/qmp_tests.cpp)
    target_link_libraries(qemu-qmp-tests PRIVATE qemu-manager-core Qt6::Test)
    add_test(NAME qemu-qmp-tests COMMAND qemu-qmp-tests)

    add_executable(qemu-vm-console-tests tests/vm_console_tests.cpp)
    target_link_libraries(qemu-vm-console-tests PRIVATE qemu-workbench-ui Qt6::Test)
    add_test(NAME qemu-vm-console-tests COMMAND qemu-vm-console-tests)
    set_tests_properties(qemu-vm-console-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(qemu-vm-session-tests tests/vm_session_tests.cpp)
    target_link_libraries(qemu-vm-session-tests PRIVATE qemu-manager-core Qt6::Test)
    add_test(NAME qemu-vm-session-tests COMMAND qemu-vm-session-tests)

    add_executable(qemu-workbench-tests tests/vm_workbench_tests.cpp)
    target_link_libraries(qemu-workbench-tests PRIVATE qemu-workbench-ui Qt6::Test)
    add_test(NAME qemu-workbench-tests COMMAND qemu-workbench-tests)
    set_tests_properties(qemu-workbench-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    foreach(test_name IN ITEMS gpu_engine_sampler vulkan_guest_probe runtime_check)
        add_executable(${test_name}_tests tests/${test_name}_tests.cpp)
        target_link_libraries(${test_name}_tests PRIVATE qemu-manager-core Qt6::Test)
        add_test(NAME ${test_name}_tests COMMAND ${test_name}_tests)
    endforeach()
endif()
