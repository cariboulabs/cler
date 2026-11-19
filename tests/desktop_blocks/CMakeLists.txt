# Math blocks tests
add_executable(math_blocks_test
    test_math_blocks.cpp
)

target_link_libraries(math_blocks_test
    gtest_main
    cler::desktop_blocks
)

# Utility blocks tests
add_executable(utility_blocks_test
    test_utility_blocks.cpp
)

target_link_libraries(utility_blocks_test
    gtest_main
    cler::desktop_blocks
)

# Sink blocks tests
add_executable(sink_blocks_test
    test_sink_blocks.cpp
)

target_link_libraries(sink_blocks_test
    gtest_main
    cler::desktop_blocks
)

# SigMF blocks tests
add_executable(sigmf_blocks_test
    test_sigmf_blocks.cpp
)

target_link_libraries(sigmf_blocks_test
    gtest_main
    cler::desktop_blocks
)

# Noise blocks tests
add_executable(noise_blocks_test
    test_noise_blocks.cpp
)

target_link_libraries(noise_blocks_test
    gtest_main
    cler::desktop_blocks
)

# Clock drift block tests
add_executable(clock_drift_block_test
    test_clock_drift_block.cpp
)

target_link_libraries(clock_drift_block_test
    gtest_main
    cler::desktop_blocks
)

# Liquid-free BPSK link tests
add_executable(bpsk_blocks_test
    test_bpsk_blocks.cpp
)

target_link_libraries(bpsk_blocks_test
    gtest_main
    cler::desktop_blocks
)

if (CLER_BUILD_BLOCKS_LIQUID)
    # Resampler blocks tests
    add_executable(resampler_blocks_test
        test_resampler_blocks.cpp
    )

    target_link_libraries(resampler_blocks_test
        gtest_main
        cler::desktop_blocks
    )

    add_executable(fm_blocks_test test_fm_blocks.cpp)
    target_link_libraries(fm_blocks_test gtest_main cler::desktop_blocks)
    add_executable(demod_blocks_test test_demod_blocks.cpp)
    target_link_libraries(demod_blocks_test gtest_main cler::desktop_blocks)
    add_executable(ais_blocks_test test_ais_blocks.cpp)
    target_link_libraries(ais_blocks_test gtest_main cler::desktop_blocks)
    add_executable(aprs_blocks_test test_aprs_blocks.cpp)
    target_link_libraries(aprs_blocks_test gtest_main cler::desktop_blocks)

    add_executable(paced_source_test test_paced_source.cpp)
    target_link_libraries(paced_source_test gtest_main cler::desktop_blocks)

    add_executable(linear_modem_blocks_test test_linear_modem_blocks.cpp)
    target_link_libraries(linear_modem_blocks_test gtest_main cler::desktop_blocks)

    add_executable(fec_blocks_test test_fec_blocks.cpp)
    target_link_libraries(fec_blocks_test gtest_main cler::desktop_blocks)
    add_executable(spectrum_block_test test_spectrum_block.cpp)
    target_link_libraries(spectrum_block_test gtest_main cler::desktop_blocks)

    # Channelizer blocks tests
    add_executable(channelizer_blocks_test
        test_channelizer_blocks.cpp
    )

    target_link_libraries(channelizer_blocks_test
        gtest_main
        cler::desktop_blocks
    )
endif()

add_executable(trigger_block_test
    test_trigger_block.cpp
)

target_link_libraries(trigger_block_test
    gtest_main
    cler::desktop_blocks
)

add_executable(source_mux_test test_source_mux.cpp)
target_link_libraries(source_mux_test gtest_main cler::desktop_blocks)
add_test(NAME source_mux_test COMMAND source_mux_test)

if(CLER_BUILD_BLOCKS_GUI)
    add_executable(gui_render_test
        test_gui_render.cpp
    )

    target_link_libraries(gui_render_test
        gtest_main
        cler::desktop_blocks
    )

    add_test(NAME gui_render_test COMMAND gui_render_test)
else()
    message(STATUS "Skipping gui_render_test because CLER_BUILD_BLOCKS_GUI is OFF")
endif()

# Register tests with CTest for discovery
add_test(NAME trigger_block_test COMMAND trigger_block_test)
add_test(NAME math_blocks_test COMMAND math_blocks_test)
add_test(NAME utility_blocks_test COMMAND utility_blocks_test)
add_test(NAME sink_blocks_test COMMAND sink_blocks_test)
add_test(NAME noise_blocks_test COMMAND noise_blocks_test)
add_test(NAME clock_drift_block_test COMMAND clock_drift_block_test)
add_test(NAME bpsk_blocks_test COMMAND bpsk_blocks_test)
add_test(NAME sigmf_blocks_test COMMAND sigmf_blocks_test)

if (CLER_BUILD_BLOCKS_LIQUID)
    add_test(NAME channelizer_blocks_test COMMAND channelizer_blocks_test)
    add_test(NAME resampler_blocks_test COMMAND resampler_blocks_test)
    add_test(NAME fm_blocks_test COMMAND fm_blocks_test)
    add_test(NAME linear_modem_blocks_test COMMAND linear_modem_blocks_test)
    add_test(NAME fec_blocks_test COMMAND fec_blocks_test)
    add_test(NAME ais_blocks_test COMMAND ais_blocks_test)
    add_test(NAME demod_blocks_test COMMAND demod_blocks_test)
    add_test(NAME aprs_blocks_test COMMAND aprs_blocks_test)
    add_test(NAME paced_source_test COMMAND paced_source_test)
    add_test(NAME spectrum_block_test COMMAND spectrum_block_test)
else()
    message(STATUS "Skipping channelizer_blocks_test because CLER_BUILD_BLOCKS_LIQUID is OFF")
    message(STATUS "Skipping resampler_blocks_test because CLER_BUILD_BLOCKS_LIQUID is OFF")
endif()
if(HACKRF_FOUND)
    add_executable(hackrf_blocks_test
        test_hackrf_blocks.cpp
    )

    target_link_libraries(hackrf_blocks_test
        gtest_main
        cler::desktop_blocks
    )

    add_test(NAME hackrf_blocks_test COMMAND hackrf_blocks_test)
else()
    message(STATUS "Skipping hackrf_blocks_test because HACKRF_FOUND is OFF")
endif()

add_executable(connector_test test_connector.cpp)
target_link_libraries(connector_test gtest_main cler::desktop_blocks)
# The e2e case needs the connector binary, which only CLER_BUILD_EXAMPLES builds.
# Without it the test self-skips that case (GTEST_SKIP on OPENWEBRX_CONNECTOR_BIN),
# so still register it -- the protocol unit tests do not need the binary.
if(TARGET openwebrx_connector)
    add_test(NAME connector_test COMMAND ${CMAKE_COMMAND} -E env
        OPENWEBRX_CONNECTOR_BIN=$<TARGET_FILE:openwebrx_connector> $<TARGET_FILE:connector_test>)
    add_dependencies(connector_test openwebrx_connector)
else()
    add_test(NAME connector_test COMMAND connector_test)
endif()

add_executable(earshot_ops_test test_earshot_ops.cpp)
target_link_libraries(earshot_ops_test gtest_main cler::desktop_blocks)
add_test(NAME earshot_ops_test COMMAND earshot_ops_test)

if (CLER_BUILD_BLOCKS_WEB)
    add_executable(web_blocks_test test_web_blocks.cpp)
    target_link_libraries(web_blocks_test gtest_main cler::desktop_blocks cler::blocks_web)
    add_test(NAME web_blocks_test COMMAND web_blocks_test)
endif()

find_program(NODE_EXECUTABLE node)
if (NODE_EXECUTABLE)
    add_test(NAME earshot_client_test COMMAND ${NODE_EXECUTABLE} --test
        ${PROJECT_SOURCE_DIR}/desktop_examples/earshot/client_tests/proto.test.mjs
        ${PROJECT_SOURCE_DIR}/desktop_examples/earshot/client_tests/panel.test.mjs
        ${PROJECT_SOURCE_DIR}/desktop_examples/earshot/client_tests/decoders.test.mjs
        ${PROJECT_SOURCE_DIR}/desktop_examples/earshot/client_tests/devices.test.mjs
        ${PROJECT_SOURCE_DIR}/desktop_examples/earshot/client_tests/recordings.test.mjs
        ${PROJECT_SOURCE_DIR}/desktop_examples/earshot/client_tests/waterfall.test.mjs
        ${PROJECT_SOURCE_DIR}/desktop_examples/earshot/client_tests/keys.test.mjs)
endif()

if (TARGET earshot)
    if (NODE_EXECUTABLE)
        add_test(NAME earshot_e2e_test COMMAND ${CMAKE_COMMAND} -E env
            EARSHOT_BIN=$<TARGET_FILE:earshot> NODE_PATH=${PROJECT_SOURCE_DIR}/tools/cler-fg/app/node_modules
            ${NODE_EXECUTABLE} ${PROJECT_SOURCE_DIR}/desktop_examples/earshot/client_tests/e2e.mjs)
    else()
        add_test(NAME earshot_e2e_test COMMAND sh -c "echo SKIP: node not found; exit 77")
    endif()
    set_tests_properties(earshot_e2e_test PROPERTIES SKIP_RETURN_CODE 77)

    if (NODE_EXECUTABLE)
        add_test(NAME earshot_integration_test COMMAND ${CMAKE_COMMAND} -E env
            EARSHOT_BIN=$<TARGET_FILE:earshot>
            ${NODE_EXECUTABLE} ${PROJECT_SOURCE_DIR}/desktop_examples/earshot/client_tests/integration.mjs)
    else()
        add_test(NAME earshot_integration_test COMMAND sh -c "echo SKIP: node not found; exit 77")
    endif()
    set_tests_properties(earshot_integration_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
endif()
