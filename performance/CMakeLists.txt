add_executable(perf_simple_linear_flow perf_simple_linear_flow.cpp)
target_link_libraries(perf_simple_linear_flow cler::desktop_blocks)

add_executable(perf_fanout_workloads perf_fanout_workloads.cpp)
target_link_libraries(perf_fanout_workloads cler::desktop_blocks)

add_executable(perf_read_write_techniques perf_read_write_techniques.cpp)
target_link_libraries(perf_read_write_techniques cler::desktop_blocks)

add_executable(perf_fused_vs_chain perf_fused_vs_chain.cpp)
target_link_libraries(perf_fused_vs_chain cler::desktop_blocks)

add_executable(perf_lora_receiver_shape perf_lora_receiver_shape.cpp)
target_link_libraries(perf_lora_receiver_shape cler::desktop_blocks)

if(UNIX)
  add_executable(perf_core_matrix perf_core_matrix.cpp)
  target_link_libraries(perf_core_matrix cler::cler)

  add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/cpugov.sh
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/cpugov.sh ${CMAKE_CURRENT_BINARY_DIR}/cpugov.sh
    COMMAND chmod +x ${CMAKE_CURRENT_BINARY_DIR}/cpugov.sh
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/cpugov.sh
    COMMENT "Copying and making cpugov.sh executable"
  )

  add_custom_target(copy_cpugov ALL
    DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/cpugov.sh
  )
endif()

add_subdirectory(compare_futuresdr)