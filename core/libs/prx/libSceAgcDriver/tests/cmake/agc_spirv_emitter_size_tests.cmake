add_test_executable(agc_spirv_emitter_size_tests EXCLUDE_FROM_ALL tests/SpirvEmitterSize.cpp)
target_link_libraries(agc_spirv_emitter_size_tests PRIVATE shader_recompiler_agc_driver libc)
set_target_properties(agc_spirv_emitter_size_tests PROPERTIES CXX_EXTENSIONS OFF)
configure_windows_unwind(agc_spirv_emitter_size_tests)

function(agc_add_emitter_switch_tests agcEmitterSuffix agcEmitterEnvironment)
    foreach(agcEmitterTest IN LISTS ARGN)
        if(NOT TARGET agc_driver_${agcEmitterTest}_tests)
            continue()
        endif()
        set(agcEmitterTestName agc_driver_${agcEmitterTest}_${agcEmitterSuffix})
        add_test(NAME ${agcEmitterTestName} COMMAND agc_driver_${agcEmitterTest}_tests)
        set_tests_properties(${agcEmitterTestName} PROPERTIES ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;${agcEmitterEnvironment}" SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
        if(WIN32)
            set_tests_properties(${agcEmitterTestName} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:libc>")
        endif()
    endforeach()
endfunction()

if(BUILD_TESTING)
    agc_add_default_test(agc_spirv_emitter_size_tests)
    agc_add_emitter_switch_tests(buffer_terms_in_guard "APS5_SPIRV_HOIST_BUFFER_TERMS=0"
            buffer_load_store buffer_descriptor_runtime scalar_buffer_runtime_word3 buffer_atomics buffer_integer_atomics
            buffer_unaligned_base buffer_raw_record_tail buffer_half_straddle)
    agc_add_emitter_switch_tests(without_peepholes "APS5_SPIRV_EMIT_PEEPHOLES=0"
            buffer_load_store buffer_descriptor_runtime scalar_buffer_runtime_word3 buffer_atomics buffer_unaligned_base
            image_table runtime_images fault_check_dedup wave32_exec_lane_bits)
    agc_add_emitter_switch_tests(lane_id_reloaded "APS5_SPIRV_LANE_ID_ONCE=0"
            wave32_exec_lane_bits exec_host_lanes wave_uniform read_lane write_lane dpp8 global_load_addtid buffer_load_store wave32_subgroup)
    agc_add_emitter_switch_tests(image_modes_apart "APS5_SPIRV_MERGE_IMAGE_MODES=0"
            image_table image_table_variants image_table_packed runtime_images image_converted_unorm fmask_image_reads bindless_images)
    if(TARGET agc_driver_bindless_images_tests)
        add_test(NAME agc_driver_bindless_images_heap_probe_tested COMMAND agc_driver_bindless_images_tests --heap)
        set_tests_properties(agc_driver_bindless_images_heap_probe_tested PROPERTIES
                ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_NO_PIPELINE_JOURNAL=1;APS5_BINDLESS_IMAGES=1;APS5_SPIRV_UNIFORM_BINDLESS_PROBES=0"
                SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
        add_test(NAME agc_driver_bindless_images_heap_image_modes_apart COMMAND agc_driver_bindless_images_tests --heap)
        set_tests_properties(agc_driver_bindless_images_heap_image_modes_apart PROPERTIES
                ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1;APS5_NO_PIPELINE_JOURNAL=1;APS5_BINDLESS_IMAGES=1;APS5_SPIRV_MERGE_IMAGE_MODES=0"
                SKIP_RETURN_CODE 77 TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
        if(WIN32)
            set_tests_properties(agc_driver_bindless_images_heap_probe_tested agc_driver_bindless_images_heap_image_modes_apart PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:libc>")
        endif()
    endif()
endif()
