if(BUILD_TESTING)
    add_test(NAME agc_driver_store_history_table COMMAND agc_driver_store_history_tests --table)
    set_tests_properties(agc_driver_store_history_table PROPERTIES
            ENVIRONMENT "APS5_STORE_HISTORY= 10000+1000 , 0x20000+0x100 "
            TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "store history table tests passed")
    add_test(NAME agc_driver_store_history_unset COMMAND agc_driver_store_history_tests --unset)
    set_tests_properties(agc_driver_store_history_unset PROPERTIES
            TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "store history unset tests passed"
            FAIL_REGULAR_EXPRESSION "\\[store history\\]")
    add_test(NAME agc_driver_store_history_bench COMMAND agc_driver_store_history_tests --bench)
    set_tests_properties(agc_driver_store_history_bench PROPERTIES
            ENVIRONMENT "APS5_STORE_HISTORY=10000+1000,20000+100"
            TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "store history bench \\(APS5_STORE_HISTORY set\\).*store history bench passed")
    add_test(NAME agc_driver_store_history_bench_unset COMMAND agc_driver_store_history_tests --bench)
    set_tests_properties(agc_driver_store_history_bench_unset PROPERTIES
            TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "store history bench \\(switch unset\\).*store history bench passed")
    add_test(NAME agc_driver_store_history_paths COMMAND agc_driver_store_history_tests --paths)
    set_tests_properties(agc_driver_store_history_paths PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_STORE_HISTORY=0+7fffffffffff"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "store history paths tests passed"
            FAIL_REGULAR_EXPRESSION "\\[watch\\]")
    add_test(NAME agc_driver_store_history_trip COMMAND agc_driver_store_history_tests --trip)
    set_tests_properties(agc_driver_store_history_trip PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_STORE_HISTORY=0+7fffffffffff;APS5_LOOP_GUARD_PROGRAMS=5b0000;APS5_LOOP_GUARD_LIMIT=0x1000;APS5_LOOP_GUARD_DUMP_DIR=${CMAKE_CURRENT_BINARY_DIR}/store-history-trip"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "\\[gpu\\] loop guard buffer 0 at 0x[0-9a-f]+\\+0x10:[^\r\n]*[\r\n]+\\[store history\\] loop guard trip of program 0x5b0000 batch [0-9]+: stores AnyPS5 made over its 1 elements[^\r\n]*[\r\n]+\\[store history\\] element 0 0x[0-9a-f]+\\+0x10: [0-9]+ stores .*\\[gpu\\] loop guard dump: .*store history trip tests passed")
    add_test(NAME agc_driver_store_history_storage COMMAND agc_driver_store_history_tests --storage)
    set_tests_properties(agc_driver_store_history_storage PROPERTIES
            ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_STORE_HISTORY=0+7fffffffffff"
            SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "store history storage tests passed")
    add_test(NAME agc_driver_store_history_waits COMMAND agc_driver_store_history_tests --waits)
    set_tests_properties(agc_driver_store_history_waits PROPERTIES
            ENVIRONMENT "APS5_STORE_HISTORY=0+7fffffffffff;APS5_GPU_WAIT_TIMEOUT_MS=50"
            TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "store history waits tests passed")
    add_test(NAME agc_driver_store_history_parse_shape COMMAND agc_driver_store_history_tests --parse)
    set_tests_properties(agc_driver_store_history_parse_shape PROPERTIES
            ENVIRONMENT "APS5_STORE_HISTORY=10000"
            TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected: APS5_STORE_HISTORY=\"10000\": \"10000\" is not <hex begin>\\+<hex size>; the value is a comma-separated list of such ranges, such as 200000000\\+10000000,80000000000\\+1000000")
    add_test(NAME agc_driver_store_history_parse_digit COMMAND agc_driver_store_history_tests --parse)
    set_tests_properties(agc_driver_store_history_parse_digit PROPERTIES
            ENVIRONMENT "APS5_STORE_HISTORY=1g000+10"
            TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected: APS5_STORE_HISTORY=\"1g000\\+10\": \"1g000\" is not a hex number")
    add_test(NAME agc_driver_store_history_parse_empty_entry COMMAND agc_driver_store_history_tests --parse)
    set_tests_properties(agc_driver_store_history_parse_empty_entry PROPERTIES
            ENVIRONMENT "APS5_STORE_HISTORY=10000+10,,20000+10"
            TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected: APS5_STORE_HISTORY=\"10000\\+10,,20000\\+10\": \"\" is not <hex begin>\\+<hex size>")
    add_test(NAME agc_driver_store_history_parse_empty_range COMMAND agc_driver_store_history_tests --parse)
    set_tests_properties(agc_driver_store_history_parse_empty_range PROPERTIES
            ENVIRONMENT "APS5_STORE_HISTORY=10000+0"
            TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected: APS5_STORE_HISTORY=\"10000\\+0\": the range \"10000\\+0\" is empty or ends past the address space")
    add_test(NAME agc_driver_store_history_parse_count COMMAND agc_driver_store_history_tests --parse)
    set_tests_properties(agc_driver_store_history_parse_count PROPERTIES
            ENVIRONMENT "APS5_STORE_HISTORY=1+1,2+1,3+1,4+1,5+1,6+1,7+1,8+1,9+1,a+1,b+1,c+1,d+1,e+1,f+1,10+1,11+1"
            TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            PASS_REGULAR_EXPRESSION "rejected: APS5_STORE_HISTORY=\"[^\"]+\": more than 16 ranges")
    if(WIN32)
        set_tests_properties(agc_driver_store_history_table agc_driver_store_history_unset agc_driver_store_history_bench agc_driver_store_history_bench_unset agc_driver_store_history_paths agc_driver_store_history_trip agc_driver_store_history_storage agc_driver_store_history_waits agc_driver_store_history_parse_shape agc_driver_store_history_parse_digit agc_driver_store_history_parse_empty_entry agc_driver_store_history_parse_empty_range agc_driver_store_history_parse_count PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:libc>")
    endif()
endif()
