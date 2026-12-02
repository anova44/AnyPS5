add_library(libSceAmpr SHARED EXCLUDE_FROM_ALL Export.cpp)
target_include_directories(libSceAmpr PRIVATE ${LIBS_INCLUDE_DIR})
target_link_libraries(libSceAmpr PRIVATE libkernel libc)
configure_windows_unwind(libSceAmpr)

if(BUILD_TESTING)
    add_test_executable(guest_ampr_tests ${LIBS_INCLUDE_DIR}/tests/GuestAmpr.cpp)
    target_include_directories(guest_ampr_tests PRIVATE ${LIBS_INCLUDE_DIR})
    target_link_libraries(guest_ampr_tests PRIVATE libSceAmpr libkernel libc)
    configure_windows_unwind(guest_ampr_tests)
    add_test_executable(guest_ampr_div_and_buffer_size_tests ${LIBS_INCLUDE_DIR}/tests/GuestAmprDivAndBufferSize.cpp)
    target_include_directories(guest_ampr_div_and_buffer_size_tests PRIVATE ${LIBS_INCLUDE_DIR})
    target_link_libraries(guest_ampr_div_and_buffer_size_tests PRIVATE libSceAmpr libkernel libc)
    configure_windows_unwind(guest_ampr_div_and_buffer_size_tests)
    add_test(NAME guest_ampr_div_and_buffer_size COMMAND guest_ampr_div_and_buffer_size_tests)
    set_tests_properties(guest_ampr_div_and_buffer_size PROPERTIES TIMEOUT 20)
    if(WIN32)
        set_tests_properties(guest_ampr_div_and_buffer_size PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:libSceAmpr>")
    endif()

    add_test(NAME guest_ampr_markers COMMAND guest_ampr_tests)
    if(WIN32)
        set_tests_properties(guest_ampr_markers PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:libSceAmpr>")
    endif()

    add_test_executable(guest_ampr_history_tests ${LIBS_INCLUDE_DIR}/tests/GuestAmprHistory.cpp)
    target_include_directories(guest_ampr_history_tests PRIVATE ${LIBS_INCLUDE_DIR})
    target_link_libraries(guest_ampr_history_tests PRIVATE libSceAmpr libkernel libc)
    configure_windows_unwind(guest_ampr_history_tests)
    foreach(amprHistoryMode IN ITEMS history unset race)
        set(amprHistoryRun ${CMAKE_CURRENT_BINARY_DIR}/ampr_history_${amprHistoryMode})
        file(MAKE_DIRECTORY ${amprHistoryRun})
        add_test(NAME guest_ampr_history_${amprHistoryMode} COMMAND guest_ampr_history_tests ${amprHistoryMode}
            WORKING_DIRECTORY ${amprHistoryRun})
        set_tests_properties(guest_ampr_history_${amprHistoryMode} PROPERTIES TIMEOUT 60)
    endforeach()
    set_tests_properties(guest_ampr_history_history PROPERTIES ENVIRONMENT "APS5_AMPR_HISTORY=1"
        PASS_REGULAR_EXPRESSION "ampr history outcome: first 1, second 2, written 0x77, counter 6, read matches, mapped 0x5151.*ampr history tests passed")
    set_tests_properties(guest_ampr_history_race PROPERTIES ENVIRONMENT "APS5_AMPR_HISTORY=1" TIMEOUT 120
        PASS_REGULAR_EXPRESSION "ampr history race: 3000 rounds, 18000 waits passed by an AMM WriteCounter, 0 named a queued AMM write, 0 sorted before the write, 0 without a recorded write.*ampr history race tests passed")
    set_tests_properties(guest_ampr_history_unset PROPERTIES
        PASS_REGULAR_EXPRESSION "ampr history outcome: first 1, second 2, written 0x77, counter 6, read matches, mapped 0x5151.*ampr history unset tests passed"
        FAIL_REGULAR_EXPRESSION "\\[ampr history\\]")
    if(WIN32)
        set_tests_properties(guest_ampr_history_history guest_ampr_history_race PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:libSceAmpr>")
        set_tests_properties(guest_ampr_history_unset PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:libSceAmpr>;APS5_AMPR_HISTORY=unset:")
    else()
        set_tests_properties(guest_ampr_history_unset PROPERTIES ENVIRONMENT_MODIFICATION "APS5_AMPR_HISTORY=unset:")
    endif()

    add_test_executable(guest_amm_placement_tests ${LIBS_INCLUDE_DIR}/tests/GuestAmmPlacement.cpp)
    target_include_directories(guest_amm_placement_tests PRIVATE ${LIBS_INCLUDE_DIR})
    target_link_libraries(guest_amm_placement_tests PRIVATE libSceAmpr libkernel libc)
    configure_windows_unwind(guest_amm_placement_tests)
    add_test(NAME guest_amm_placement COMMAND guest_amm_placement_tests)
    set_tests_properties(guest_amm_placement PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    if(WIN32)
        set_tests_properties(guest_amm_placement PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:libSceAmpr>")
    endif()

    add_test_executable(guest_ampr_threads_tests ${LIBS_INCLUDE_DIR}/tests/GuestAmprThreads.cpp)
    target_include_directories(guest_ampr_threads_tests PRIVATE ${LIBS_INCLUDE_DIR})
    target_link_libraries(guest_ampr_threads_tests PRIVATE libSceAmpr libkernel libc)
    configure_windows_unwind(guest_ampr_threads_tests)
    add_test(NAME guest_ampr_threads COMMAND guest_ampr_threads_tests)
    if(WIN32)
        set_tests_properties(guest_ampr_threads PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:libSceAmpr>")
    endif()

    if(MINGW OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        enable_language(ASM)
        add_test_executable(guest_ampr_cpp_error_tests
            ${LIBS_INCLUDE_DIR}/tests/GuestAmprCppError.cpp
            ${LIBS_INCLUDE_DIR}/tests/GuestAmprCppError.S)
        target_include_directories(guest_ampr_cpp_error_tests PRIVATE ${LIBS_INCLUDE_DIR})
        target_link_libraries(guest_ampr_cpp_error_tests PRIVATE libSceAmpr libkernel libc)
        configure_windows_unwind(guest_ampr_cpp_error_tests)
        add_test(NAME guest_ampr_cpp_error COMMAND guest_ampr_cpp_error_tests)
        set_tests_properties(guest_ampr_cpp_error PROPERTIES TIMEOUT 10)
        if(WIN32)
            set_tests_properties(guest_ampr_cpp_error PROPERTIES ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:libSceAmpr>")
        endif()
    endif()
endif()
