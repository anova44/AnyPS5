if(BUILD_TESTING)
    add_test(NAME agc_driver_watch_writes_table COMMAND agc_driver_watch_writes_tests --table)
    set_tests_properties(agc_driver_watch_writes_table PROPERTIES
            ENVIRONMENT "APS5_WATCH_WRITES_PROGRAMS= 1a0000 ,\t0x1B0000 "
            TIMEOUT 60 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "watch writes table tests passed")
    add_test(NAME agc_driver_watch_writes_paths COMMAND agc_driver_watch_writes_tests --paths)
    set_tests_properties(agc_driver_watch_writes_paths PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_WATCH_WRITES_PROGRAMS=7a0000"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "\\[watch\\] 0x[0-9a-f]+\\+0x2000 watched by program 0x7a0000 \\(batch [0-9]+, token 0, element 0\\) written by GPU write note of dispatch program 0x7b0000 element 0 range 0x[0-9a-f]+\\+0x2000 batch [0-9]+[\r\n].*watch writes paths tests passed")
    add_test(NAME agc_driver_watch_writes_unwatched COMMAND agc_driver_watch_writes_tests --paths)
    set_tests_properties(agc_driver_watch_writes_unwatched PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_WATCH_WRITES_PROGRAMS=7f0000"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "watch writes unwatched tests passed"
            FAIL_REGULAR_EXPRESSION "\\[watch\\]")
    add_test(NAME agc_driver_watch_writes_unset COMMAND agc_driver_watch_writes_tests --paths)
    set_tests_properties(agc_driver_watch_writes_unset PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "watch writes unwatched tests passed"
            FAIL_REGULAR_EXPRESSION "\\[watch\\]")
    add_test(NAME agc_driver_watch_writes_draws COMMAND agc_driver_watch_writes_tests --draws)
    set_tests_properties(agc_driver_watch_writes_draws PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_WATCH_WRITES_PROGRAMS=7e0000"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "written by GPU write note of draw program 0x7e8000 element 1 range 0x[0-9a-f]+\\+0x8 batch [0-9]+[\r\n].*watch writes draws tests passed")
    add_test(NAME agc_driver_watch_writes_sync_draws COMMAND agc_driver_watch_writes_tests --draws)
    set_tests_properties(agc_driver_watch_writes_sync_draws PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_SYNC_DRAWS=1;APS5_WATCH_WRITES_PROGRAMS=7e0000"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "written by GPU write note of synchronous draw program 0x7e8000 element 1 range 0x[0-9a-f]+\\+0x8 batch -[\r\n].*watch writes draws tests passed")
    add_test(NAME agc_driver_watch_writes_sync_draws_unset COMMAND agc_driver_watch_writes_tests --draws)
    set_tests_properties(agc_driver_watch_writes_sync_draws_unset PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_SYNC_DRAWS=1"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "watch writes draws outcome: synchronous draws, stored 0x3f800000 0x3f800000.*watch writes draws unwatched tests passed"
            FAIL_REGULAR_EXPRESSION "\\[watch\\]")
    add_test(NAME agc_driver_watch_writes_dma COMMAND agc_driver_watch_writes_tests --dma)
    set_tests_properties(agc_driver_watch_writes_dma PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_DRAW_PIPELINE=1;APS5_PIPELINED_DRAWS=32;APS5_PIPELINE_DISPATCH=1;APS5_NO_HOST_IMPORT=1;APS5_WATCH_WRITES_PROGRAMS=7a0000"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "written by packet store \\(by the CPU after a device wait, over the 64 KiB GPU store limit\\), packet DMA_DATA on queue 0x0 range 0x[0-9a-f]+\\+0x20000 batch [0-9]+[\r\n].*watch writes dma tests passed")
    add_test(NAME agc_driver_watch_writes_dma_without_device COMMAND agc_driver_watch_writes_tests --dma-without-device)
    set_tests_properties(agc_driver_watch_writes_dma_without_device PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_DRAW_PIPELINE=1;APS5_PIPELINED_DRAWS=32;APS5_PIPELINE_DISPATCH=1;APS5_NO_HOST_IMPORT=1;APS5_WATCH_WRITES_PROGRAMS=7a0000"
            TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "written by packet store \\(by the CPU without a device\\), packet DMA_DATA on queue 0x0 range 0x[0-9a-f]+\\+0x20000 batch -[\r\n].*watch writes dma tests passed")
    add_test(NAME agc_driver_watch_writes_dma_unset COMMAND agc_driver_watch_writes_tests --dma)
    set_tests_properties(agc_driver_watch_writes_dma_unset PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_DRAW_PIPELINE=1;APS5_PIPELINED_DRAWS=32;APS5_PIPELINE_DISPATCH=1;APS5_NO_HOST_IMPORT=1"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "watch writes dma unset tests passed"
            FAIL_REGULAR_EXPRESSION "\\[watch\\]")
    add_test(NAME agc_driver_watch_writes_stamps COMMAND agc_driver_watch_writes_tests --stamps)
    set_tests_properties(agc_driver_watch_writes_stamps PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_WATCH_WRITES_PROGRAMS=7d0000;APS5_LOOP_GUARD_PROGRAMS=7d0000"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "\\[watch\\] stamp 0x[0-9a-f]+\\+0x10 program 0x7d0000 \\(batch [0-9]+, token 0, element 0\\): fnv1a64 0x[0-9a-f]+ over the first 0x10 bytes as the dispatch left them.*watch writes stamps tests passed")
    add_test(NAME agc_driver_watch_writes_stamps_window COMMAND agc_driver_watch_writes_tests --stamps)
    set_tests_properties(agc_driver_watch_writes_stamps_window PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_WATCH_WRITES_PROGRAMS=7d0000;APS5_LOOP_GUARD_PROGRAMS=7d0000;APS5_WATCH_WRITES_STAMP_WINDOW= 0x4+4 "
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "\\[watch\\] stamp 0x[0-9a-f]+\\+0x10 program 0x7d0000 \\(batch [0-9]+, token 0, element 0\\): fnv1a64 0x[0-9a-f]+ over the 0x4 bytes at \\+0x4 as the dispatch left them.*watch writes stamps tests passed")
    add_test(NAME agc_driver_watch_writes_guest_store COMMAND agc_driver_watch_writes_tests --guest-store)
    set_tests_properties(agc_driver_watch_writes_guest_store PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_NO_HOST_IMPORT=1;APS5_WATCH_WRITES_PROGRAMS=7a0000"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "written by guest CPU store \\(write watch\\), found when program 0x7a0000 watched the range again range 0x[0-9a-f]+\\+0x2000 batch [0-9]+.*watch writes guest store tests passed")
    add_test(NAME agc_driver_watch_writes_parse_blank COMMAND agc_driver_watch_writes_tests --parse)
    set_tests_properties(agc_driver_watch_writes_parse_blank PROPERTIES
            ENVIRONMENT "APS5_WATCH_WRITES_PROGRAMS=7a0000 7b0000"
            TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected: APS5_WATCH_WRITES_PROGRAMS=\"7a0000 7b0000\": \"7a0000 7b0000\" is not a hex program address; the value is a comma-separated list of hex code addresses, such as 7a0000,0x7b0000")
    add_test(NAME agc_driver_watch_writes_parse_empty COMMAND agc_driver_watch_writes_tests --parse)
    set_tests_properties(agc_driver_watch_writes_parse_empty PROPERTIES
            ENVIRONMENT "APS5_WATCH_WRITES_PROGRAMS=7a0000,,7b0000"
            TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected: APS5_WATCH_WRITES_PROGRAMS=\"7a0000,,7b0000\": \"\" is not a hex program address")
    add_test(NAME agc_driver_watch_writes_parse_digit COMMAND agc_driver_watch_writes_tests --parse)
    set_tests_properties(agc_driver_watch_writes_parse_digit PROPERTIES
            ENVIRONMENT "APS5_WATCH_WRITES_PROGRAMS=0x7g0000"
            TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected: APS5_WATCH_WRITES_PROGRAMS=\"0x7g0000\": \"0x7g0000\" is not a hex program address")
    add_test(NAME agc_driver_watch_writes_parse_window_digit COMMAND agc_driver_watch_writes_tests --parse)
    set_tests_properties(agc_driver_watch_writes_parse_window_digit PROPERTIES
            ENVIRONMENT "APS5_WATCH_WRITES_PROGRAMS=7a0000;APS5_WATCH_WRITES_STAMP_WINDOW=1000+8g0"
            TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected: APS5_WATCH_WRITES_STAMP_WINDOW=\"1000\\+8g0\": \"8g0\" is not a hex number; the value is <hex offset>\\+<hex bytes> into each stamped element, such as 1000\\+800")
    add_test(NAME agc_driver_watch_writes_parse_window_shape COMMAND agc_driver_watch_writes_tests --parse)
    set_tests_properties(agc_driver_watch_writes_parse_window_shape PROPERTIES
            ENVIRONMENT "APS5_WATCH_WRITES_PROGRAMS=7a0000;APS5_WATCH_WRITES_STAMP_WINDOW=1000"
            TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected: APS5_WATCH_WRITES_STAMP_WINDOW=\"1000\": the value is <hex offset>\\+<hex bytes> into each stamped element")
    add_test(NAME agc_driver_watch_writes_parse_device COMMAND agc_driver_watch_writes_tests --parse-device)
    set_tests_properties(agc_driver_watch_writes_parse_device PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_WATCH_WRITES_PROGRAMS=7a0000 7b0000"
            SKIP_RETURN_CODE 77 TIMEOUT 60 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected at device creation: APS5_WATCH_WRITES_PROGRAMS=\"7a0000 7b0000\": \"7a0000 7b0000\" is not a hex program address")
    add_test(NAME agc_driver_watch_writes_parse_device_window COMMAND agc_driver_watch_writes_tests --parse-device)
    set_tests_properties(agc_driver_watch_writes_parse_device_window PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_WATCH_WRITES_PROGRAMS=7a0000;APS5_WATCH_WRITES_STAMP_WINDOW=1000"
            SKIP_RETURN_CODE 77 TIMEOUT 60 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected at device creation: APS5_WATCH_WRITES_STAMP_WINDOW=\"1000\": the value is <hex offset>\\+<hex bytes> into each stamped element")
    add_test(NAME agc_driver_watch_writes_outcome COMMAND ${CMAKE_COMMAND}
            -DFIXTURE=$<TARGET_FILE:agc_driver_watch_writes_tests>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/WatchWritesOutcome.cmake)
    set_tests_properties(agc_driver_watch_writes_outcome PROPERTIES TIMEOUT 650 SKIP_REGULAR_EXPRESSION "watch writes outcome: skipped, no usable Vulkan device")
    if(WIN32)
        set_tests_properties(agc_driver_watch_writes_table agc_driver_watch_writes_paths agc_driver_watch_writes_unwatched agc_driver_watch_writes_unset agc_driver_watch_writes_draws agc_driver_watch_writes_sync_draws agc_driver_watch_writes_sync_draws_unset agc_driver_watch_writes_dma agc_driver_watch_writes_dma_without_device agc_driver_watch_writes_dma_unset agc_driver_watch_writes_stamps agc_driver_watch_writes_stamps_window agc_driver_watch_writes_guest_store agc_driver_watch_writes_parse_blank agc_driver_watch_writes_parse_empty agc_driver_watch_writes_parse_digit agc_driver_watch_writes_parse_window_digit agc_driver_watch_writes_parse_window_shape agc_driver_watch_writes_parse_device agc_driver_watch_writes_parse_device_window agc_driver_watch_writes_outcome PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:libc>")
    endif()
endif()
