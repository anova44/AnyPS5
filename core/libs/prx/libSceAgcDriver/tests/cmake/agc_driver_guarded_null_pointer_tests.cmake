if(BUILD_TESTING)
    add_test(NAME agc_driver_guarded_direct_root COMMAND agc_driver_guarded_null_pointer_tests --direct-root-only)
    set_tests_properties(agc_driver_guarded_direct_root PROPERTIES
        ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1" SKIP_RETURN_CODE 77 TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    add_test(NAME agc_driver_guarded_null_pointer_srt_guards_kept COMMAND agc_driver_guarded_null_pointer_tests)
    set_tests_properties(agc_driver_guarded_null_pointer_srt_guards_kept PROPERTIES
        ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_SPIRV_SRT_GATE=0" SKIP_RETURN_CODE 77 TIMEOUT 60 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    if(WIN32)
        set_tests_properties(agc_driver_guarded_direct_root agc_driver_guarded_null_pointer_srt_guards_kept PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:libc>")
    endif()
endif()
