if(BUILD_TESTING)
    add_test(NAME agc_driver_loop_guard_programs_listed COMMAND agc_driver_loop_guard_programs_tests)
    set_tests_properties(agc_driver_loop_guard_programs_listed PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_LOOP_GUARD_PROGRAMS=5a9e00,0xA906200;APS5_LOOP_GUARD_LIMIT=0x1000"
            SKIP_RETURN_CODE 77 TIMEOUT 60 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "\\[gpu\\] loop guard: the loop exit at pc 0x[0-9a-f]+ of shader 0x5a9e00 ran past 4096 evaluations[\r\n]+\\[gpu\\] loop guard dispatch: program 0x5a9e00, groups 1x1x1, token [0-9]+, batch [0-9]+, 1 buffer elements, first 64 bytes of each copied after the dispatch[\r\n]+\\[gpu\\] loop guard buffer 0 at 0x[0-9a-f]+\\+0x10: 00000000 0000000[23] [0-9a-f]+ 00000000[\r\n].*\\[gpu\\] loop guard dispatch: program 0x5a9e00, groups 2x1x1( \\(indirect at 0x[0-9a-f]+, as the dispatch read them\\))?, token .*\\[gpu\\] loop guard dispatch: program 0x5a9e00, groups 3x1x1, token [0-9]+, batch [0-9]+, 1 buffer elements, first 64 bytes of each copied after the dispatch[\r\n]+\\[gpu\\] loop guard buffer 0 at 0x[0-9a-f]+\\+0x10: 00000000 0000000[23] 00001001 00000000[\r\n].*loop guard programs tests passed"
            FAIL_REGULAR_EXPRESSION "\\[gpu\\] loop guard dump|. bound: |. copy-back|first [0-9]+ bytes of each copied after the dispatch, the first")
    add_test(NAME agc_driver_loop_guard_programs_dump COMMAND agc_driver_loop_guard_programs_tests --dump-files)
    set_tests_properties(agc_driver_loop_guard_programs_dump PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_LOOP_GUARD_PROGRAMS=5a9e00;APS5_LOOP_GUARD_LIMIT=0x1000;APS5_LOOP_GUARD_DUMP_KIB=4;APS5_LOOP_GUARD_DUMP_DIR=${CMAKE_CURRENT_BINARY_DIR}/loop-guard-dump-files"
            SKIP_RETURN_CODE 77 TIMEOUT 60 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "\\[gpu\\] loop guard dispatch: program 0x5a9e00, groups 1x1x1, token [0-9]+, batch [0-9]+, 1 buffer elements, first 4096 bytes of each copied after the dispatch, the first 64 of them printed[\r\n]+\\[gpu\\] loop guard buffer 0 at 0x[0-9a-f]+\\+0x10: 00000000 0000000[23] [0-9a-f]+ 33333333. bound: CPU copy of guest memory, written back by the CPU after the batch, region 0x[0-9a-f]+\\+0x10. written, stride 0. (no pending GPU write note|newest GPU write note [0-9]+ in batch [0-9]+) \\(dispatch batch [0-9]+\\)[\r\n]+\\[gpu\\] loop guard dump: [^\r\n]*loop-guard-[0-9]+-1\\.txt[\r\n].*\\[gpu\\] loop guard buffer 0 at 0x[0-9a-f]+\\+0x2000: 00000000 0000000[23] [0-9a-f]+ a5000003 a5000004 [0-9a-f ]+. bound: in place from host import 0x[0-9a-f]+\\+0x[0-9a-f]+[^\r\n]*, region 0x[0-9a-f]+\\+0x2000. written, stride 0. [^\r\n]+[\r\n]+\\[gpu\\] loop guard dump: [^\r\n]*loop-guard-[0-9]+-2\\.txt[\r\n].*\\[gpu\\] loop guard buffer 0 at 0x[0-9a-f]+\\+0x8000: 00000000 0000000[23] [0-9a-f]+ a5002003 [0-9a-f ]+. bound: staged device-local copy, copied in from the import, copy-back pending, region 0x[0-9a-f]+\\+0x8000. copy-back: changed bytes. written, stride 0. [^\r\n]+[\r\n]+\\[gpu\\] loop guard dump: [^\r\n]*loop-guard-[0-9]+-3\\.txt[\r\n].*\\[gpu\\] loop guard dump: [^\r\n]*loop-guard-[0-9]+-8\\.txt[\r\n].*\\[gpu\\] loop guard dump: not written, the first 8 trips of this run were dumped.*loop guard dump files tests passed"
            FAIL_REGULAR_EXPRESSION "loop guard dump: not written[^\r\n]*[\r\n].*loop guard dump: not written")
    add_test(NAME agc_driver_loop_guard_programs_spirv COMMAND ${CMAKE_COMMAND}
            -DFIXTURE=$<TARGET_FILE:agc_driver_loop_guard_programs_tests>
            -DOUTPUT_ROOT=${CMAKE_CURRENT_BINARY_DIR}/loop-guard-tests
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/LoopGuardProgramsSpirv.cmake)
    set_tests_properties(agc_driver_loop_guard_programs_spirv PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "loop guard programs SPIR-V: skipped, no usable Vulkan device")
    if(WIN32)
        set_tests_properties(agc_driver_loop_guard_programs_listed agc_driver_loop_guard_programs_dump agc_driver_loop_guard_programs_spirv PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:libc>")
    endif()
endif()
