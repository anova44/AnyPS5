if(BUILD_TESTING)
    add_test(NAME agc_driver_loop_guard_programs_listed COMMAND agc_driver_loop_guard_programs_tests)
    set_tests_properties(agc_driver_loop_guard_programs_listed PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_LOOP_GUARD_PROGRAMS=5a9e00,0xA906200;APS5_LOOP_GUARD_LIMIT=0x1000"
            SKIP_RETURN_CODE 77 TIMEOUT 60 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "\\[gpu\\] loop guard: the loop exit at pc 0x[0-9a-f]+ of shader 0x5a9e00 ran past 4096 evaluations[\r\n]+\\[gpu\\] loop guard dispatch: program 0x5a9e00, groups 1x1x1, token [0-9]+, batch [0-9]+, 1 buffer elements, first 64 bytes of each copied after the dispatch[\r\n]+\\[gpu\\] loop guard buffer 0 at 0x[0-9a-f]+\\+0x10: 00000000 0000000[23] [0-9a-f]+ 00000000[\r\n].*\\[gpu\\] loop guard dispatch: program 0x5a9e00, groups 2x1x1( \\(indirect at 0x[0-9a-f]+, as the dispatch read them\\))?, token .*\\[gpu\\] loop guard dispatch: program 0x5a9e00, groups 3x1x1, token [0-9]+, batch [0-9]+, 1 buffer elements, first 64 bytes of each copied after the dispatch[\r\n]+\\[gpu\\] loop guard buffer 0 at 0x[0-9a-f]+\\+0x10: 00000000 0000000[23] 00001001 00000000[\r\n].*loop guard programs tests passed")
    add_test(NAME agc_driver_loop_guard_programs_spirv COMMAND ${CMAKE_COMMAND}
            -DFIXTURE=$<TARGET_FILE:agc_driver_loop_guard_programs_tests>
            -DOUTPUT_ROOT=${CMAKE_CURRENT_BINARY_DIR}/loop-guard-tests
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/LoopGuardProgramsSpirv.cmake)
    set_tests_properties(agc_driver_loop_guard_programs_spirv PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "loop guard programs SPIR-V: skipped, no usable Vulkan device")
    if(WIN32)
        set_tests_properties(agc_driver_loop_guard_programs_listed agc_driver_loop_guard_programs_spirv PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:libc>")
    endif()
endif()
