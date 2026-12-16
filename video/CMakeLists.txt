cmake_minimum_required(VERSION 3.20)
project(evq_video LANGUAGES CXX)
set(CMAKE_AUTOMOC OFF)
set(CMAKE_AUTOUIC OFF)
set(CMAKE_AUTORCC OFF)
include(CTest)
find_package(Threads REQUIRED)

option(EVQ_ENABLE_NVDEC "Build the Linux IV42 / NVIDIA AV1 backend" OFF)
add_library(evq_video INTERFACE)
target_compile_features(evq_video INTERFACE cxx_std_17)
target_include_directories(evq_video INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(evq_video INTERFACE Threads::Threads)

if(BUILD_TESTING)
    add_executable(video_vnc_delivery tests/vnc_delivery.cpp)
    target_include_directories(video_vnc_delivery PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../patches/qemu_display")
    target_link_libraries(video_vnc_delivery PRIVATE evq_video)
    add_test(NAME video_vnc_delivery COMMAND video_vnc_delivery)
    add_executable(video_vnc_flow tests/vnc_flow.cpp)
    target_include_directories(video_vnc_flow PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../patches/qemu_display")
    target_link_libraries(video_vnc_flow PRIVATE evq_video)
    add_test(NAME video_vnc_flow COMMAND video_vnc_flow)
    add_executable(video_vnc_h264 tests/vnc_h264.cpp)
    target_include_directories(video_vnc_h264 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../patches/qemu_display/h264")
    target_link_libraries(video_vnc_h264 PRIVATE evq_video)
    add_test(NAME video_vnc_h264 COMMAND video_vnc_h264)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        include(CheckLanguage)
        check_language(C)
        if(CMAKE_C_COMPILER)
            enable_language(C)
            add_executable(video_venus_clock tools/venus_clock.c)
            target_compile_features(video_venus_clock PRIVATE c_std_11)
        endif()
    endif()
    foreach(test IN ITEMS frames pool surfaces window_blt window_feedback window_submit window_ticket window_consumer window_pool window_region)
        add_executable(video_${test} tests/${test}.cpp)
        target_link_libraries(video_${test} PRIVATE evq_video)
        add_test(NAME video_${test} COMMAND video_${test})
    endforeach()
    add_test(NAME video_window_submit_enabled COMMAND video_window_submit 1)
    add_test(NAME video_window_submit_trace COMMAND video_window_submit 1 trace)
    add_test(NAME video_window_submit_control COMMAND video_window_submit 0 trace)
    add_test(NAME video_window_submit_invalid COMMAND video_window_submit 10 trace)
    if(WIN32 AND MINGW)
        enable_language(C)
        # These probes require a visible desktop or an elevated ETW session.
        # Build them explicitly. Never open a window or request UAC in CTest.
        add_executable(video_numbered EXCLUDE_FROM_ALL tools/desktop/numbered.c)
        target_link_libraries(video_numbered PRIVATE d3d11 dxgi dxguid uuid gdi32)
        add_executable(video_desktop_anchor EXCLUDE_FROM_ALL tools/desktop/anchor.c)
        add_executable(video_window_visual EXCLUDE_FROM_ALL tests/window_visual_win32.cpp)
        target_compile_features(video_window_visual PRIVATE cxx_std_17)
        target_link_libraries(video_window_visual PRIVATE dcomp d3d11 dxgi dxguid dwmapi gdi32)
        add_executable(video_window_pair EXCLUDE_FROM_ALL tests/window_pair_win32.c)
        target_link_libraries(video_window_pair PRIVATE d3d11 dxgi dxguid dwmapi gdi32)
        add_executable(video_window_route EXCLUDE_FROM_ALL tools/window_route_win32.c)
        target_link_libraries(video_window_route PRIVATE advapi32 tdh)
        add_executable(video_window_clock tools/window_clock_win32.c)
        target_link_libraries(video_window_clock PRIVATE advapi32)
        add_executable(video_window_spare tests/window_spare_win32.c)
        add_executable(video_window_flush tests/window_flush_win32.c)
        add_test(NAME video_window_flush COMMAND video_window_flush)
        set_tests_properties(video_window_flush PROPERTIES TIMEOUT 20)
        add_executable(video_window_slot tests/window_slot_win32.c)
        add_test(NAME video_window_slot COMMAND video_window_slot)
        set_tests_properties(video_window_slot PROPERTIES TIMEOUT 20)
        add_test(NAME video_window_spare COMMAND video_window_spare)
        set_tests_properties(video_window_spare PROPERTIES TIMEOUT 20)
    endif()
    # The offline audit must not make Python a requirement for the core.
    find_package(Python3 3.8 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        if(WIN32 AND MINGW AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
            add_test(NAME video_plane_worker COMMAND Python3::Interpreter -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_plane_worker_win32.py" "${CMAKE_C_COMPILER}")
        endif()
        add_test(NAME video_desktop_transport COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_desktop_transport.py")
        add_test(NAME video_desktop_delivery COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_desktop_delivery.py")
        add_test(NAME video_desktop_playback COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_desktop_playback.py")
        set_tests_properties(video_desktop_delivery video_desktop_playback PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME video_presentation COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/presentation.py")
        add_test(NAME video_venus_timeline COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_venus_timeline.py")
        add_test(NAME video_profile COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_video_profile.py")
        add_test(NAME video_copy_clock COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_venus_copy_clock.py")
        add_test(NAME video_window_timing COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_window_timing.py")
        add_test(NAME video_window_clock_analysis COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_window_clock.py")
        add_test(NAME video_window_producer COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_window_producer.py")
        add_test(NAME video_window_pool_trace COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_window_pool.py")
        add_test(NAME video_window_handoff COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_window_handoff.py")
        add_test(NAME video_window_receipts COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_window_receipts.py")
        add_test(NAME video_edge_window COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_edge_window.py")
        add_test(NAME video_edge_readback COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_edge_readback.py")
        add_test(NAME video_venus_placement COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_venus_placement.py")
        add_test(NAME video_edge_selection COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_edge_selection.py")
        add_test(NAME video_edge_deadlines COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_edge_deadlines.py")
        add_test(NAME video_edge_producer COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_edge_producer.py")
        add_test(NAME video_edge_first_frame COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_edge_first_frame.py")
        add_test(NAME video_edge_startup COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_edge_startup.py")
        add_test(NAME video_display_clock COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_display_clock.py")
        add_test(NAME video_edge_wake COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_edge_wake.py")
    endif()
endif()

if(EVQ_ENABLE_NVDEC)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8
       OR NOT CMAKE_CXX_BYTE_ORDER STREQUAL "LITTLE_ENDIAN")
        message(FATAL_ERROR "The IV42 host requires 64-bit little-endian Linux")
    endif()
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    find_path(NV_CODEC_INCLUDE ffnvcodec/dynlink_cuviddec.h REQUIRED)
    find_file(MINGW_DXVA_HEADER dxva.h HINTS /usr/x86_64-w64-mingw32/include REQUIRED)
    # A number of Linux distributions still ship MinGW without AV1.
    # Check the same declarations used by the generator before compiling.
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_dxva.py"
                "${MINGW_DXVA_HEADER}"
        RESULT_VARIABLE dxva_status ERROR_VARIABLE dxva_reason)
    if(NOT dxva_status EQUAL 0)
        message(FATAL_ERROR "${dxva_reason}")
    endif()
    set(abi "${CMAKE_CURRENT_BINARY_DIR}/dxva-av1-abi.h")
    add_custom_command(OUTPUT "${abi}"
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_dxva.py"
            "${MINGW_DXVA_HEADER}" "${abi}"
        DEPENDS cmake/generate_dxva.py "${MINGW_DXVA_HEADER}" VERBATIM)
    add_library(evq_nvdec STATIC src/nvdec.cpp "${abi}")
    target_include_directories(evq_nvdec PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_include_directories(evq_nvdec PUBLIC src "${NV_CODEC_INCLUDE}")
    target_link_libraries(evq_nvdec PUBLIC evq_video PRIVATE ${CMAKE_DL_LIBS})
    add_executable(evq-video-host src/main.cpp src/worker.cpp src/iv42_bar.cpp)
    target_link_libraries(evq-video-host PRIVATE evq_nvdec)
    if(BUILD_TESTING)
        add_test(NAME video_transport COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/transport.py" $<TARGET_FILE:evq-video-host>)
        set_tests_properties(video_transport PROPERTIES TIMEOUT 45)
    endif()
endif()

option(EVQ_ENABLE_VENUS_AV1 "Build the optional DXVA AV1 / Vulkan Video bridge" OFF)
if(EVQ_ENABLE_VENUS_AV1)
    enable_language(C)
    add_subdirectory(guest/venus)
endif()

option(EVQ_ENABLE_VK_LAYER "Build the Windows NV12 explicit layer" OFF)
if(EVQ_ENABLE_VK_LAYER)
    if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "The NV12 layer requires a 64-bit Windows target")
    endif()
    enable_language(C)
    find_path(EVQ_VK_INCLUDE vulkan/vk_layer.h HINTS "$ENV{VULKAN_SDK}/Include" REQUIRED)
    add_library(evq_guest_config INTERFACE)
    target_include_directories(evq_guest_config INTERFACE "${EVQ_VK_INCLUDE}")
    target_compile_definitions(evq_guest_config INTERFACE _WIN32_WINNT=0x0a00)
    target_compile_features(evq_guest_config INTERFACE c_std_11)
    if(MINGW)
        target_link_options(evq_guest_config INTERFACE -static-libgcc)
        target_compile_options(evq_guest_config INTERFACE -Wno-cast-function-type)
    endif()
    add_library(evq_layer SHARED guest/layer.c guest/cache.c)
    set_target_properties(evq_layer PROPERTIES PREFIX "" OUTPUT_NAME "evq_video")
    target_link_libraries(evq_layer PRIVATE evq_guest_config)
    file(GENERATE OUTPUT "$<TARGET_FILE_DIR:evq_layer>/evq_video.json"
         INPUT "${CMAKE_CURRENT_SOURCE_DIR}/guest/evq_video.json")
    if(BUILD_TESTING)
        add_executable(video_guest_cache tests/guest_cache.c)
        target_link_libraries(video_guest_cache PRIVATE evq_guest_config)
        add_test(NAME video_guest_cache COMMAND video_guest_cache)
        set_tests_properties(video_guest_cache PROPERTIES TIMEOUT 45)

        option(EVQ_TEST_VK_DEVICE "Run real NV12 external memory tests (Windows Vulkan 1.2)" OFF)
        if(EVQ_TEST_VK_DEVICE)
            find_package(Vulkan REQUIRED)
            add_executable(video_guest_vulkan tests/guest_vulkan.c)
            target_include_directories(video_guest_vulkan PRIVATE guest)
            target_link_libraries(video_guest_vulkan PRIVATE evq_guest_config Vulkan::Vulkan)
            add_dependencies(video_guest_vulkan evq_layer)
            function(evq_kmt_test w h mode mib)
                set(name "video_kmt_${w}x${h}_${mode}_${mib}")
                add_test(NAME "${name}" COMMAND video_guest_vulkan "${w}" "${h}" "${mode}")
                if(mode STREQUAL "hint")
                    set(mode "${w}x${h}")
                endif()
                set_tests_properties("${name}" PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30
                    RUN_SERIAL TRUE ENVIRONMENT
                    "VK_LAYER_PATH=$<TARGET_FILE_DIR:evq_layer>;EVQ_VIDEO_NV12=${mode};EVQ_VIDEO_COUNT=14;EVQ_VIDEO_DELAY_MS=0;EVQ_VIDEO_TTL_MS=90000;EVQ_VIDEO_BUDGET_MIB=${mib}")
            endfunction()
            foreach(mode IN ITEMS off auto hint)
                evq_kmt_test(640 360 "${mode}" 21)
                evq_kmt_test(854 480 "${mode}" 21)
                evq_kmt_test(1280 720 "${mode}" 21)
                evq_kmt_test(1920 1080 "${mode}" 21)
            endforeach()
            evq_kmt_test(1280 720 hint 5)
        endif()
    endif()
endif()

option(EVQ_ENABLE_VK_REPLAY "Build the optional Linux CUDA/Vulkan interop experiment" OFF)
if(EVQ_ENABLE_VK_REPLAY)
    if(NOT EVQ_ENABLE_NVDEC)
        message(FATAL_ERROR "EVQ_ENABLE_VK_REPLAY requires EVQ_ENABLE_NVDEC")
    endif()
    find_package(Vulkan REQUIRED)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    find_library(EVQ_CUDA_DRIVER NAMES cuda libcuda.so.1 REQUIRED)
    find_program(EVQ_GLSLANG glslangValidator REQUIRED)
    set(spirv "${CMAKE_CURRENT_BINARY_DIR}/color.spv")
    add_custom_command(OUTPUT "${spirv}"
        COMMAND "${EVQ_GLSLANG}" -V "${CMAKE_CURRENT_SOURCE_DIR}/tools/color.comp" -o "${spirv}"
        DEPENDS tools/color.comp VERBATIM)
    add_executable(evq-vk-replay tools/vulkan_replay.cpp tools/vulkan_sink.cpp "${spirv}")
    target_link_libraries(evq-vk-replay PRIVATE evq_nvdec Vulkan::Vulkan
        OpenSSL::Crypto "${EVQ_CUDA_DRIVER}")
endif()
