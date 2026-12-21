include(FetchContent)

find_package(GTest CONFIG QUIET)
if(NOT TARGET GTest::gtest_main)
  if(WIN32)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  endif()

  # GoogleTest is test infrastructure, not a shipped RPC artifact. Keep it
  # static even if a parent project enables BUILD_SHARED_LIBS globally.
  set(_hako_pdu_rpc_saved_build_shared_libs "${BUILD_SHARED_LIBS}")
  set(BUILD_SHARED_LIBS OFF)
  FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.15.2
  )
  FetchContent_MakeAvailable(googletest)
  set(BUILD_SHARED_LIBS "${_hako_pdu_rpc_saved_build_shared_libs}")
  unset(_hako_pdu_rpc_saved_build_shared_libs)
endif()

# Native contract tests retain the fully static RPC boundary that was already
# validated on all supported platforms. The shared C API boundary is exercised
# separately by the Python CFFI integration suite.
set(HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY hakoniwa_pdu_rpc::rpc)

add_executable(hakoniwa_pdu_shm_rpc_client_test shm_rpc_client_endpoint_test.cpp)
target_link_libraries(hakoniwa_pdu_shm_rpc_client_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
if(HAKO_PDU_RPC_ENABLE_SHM)
  target_compile_definitions(hakoniwa_pdu_shm_rpc_client_test PRIVATE HAKO_PDU_RPC_ENABLE_SHM=1)
endif()
add_test(NAME hakoniwa_pdu_shm_rpc_client_test COMMAND hakoniwa_pdu_shm_rpc_client_test)
set_tests_properties(hakoniwa_pdu_shm_rpc_client_test PROPERTIES TIMEOUT 30)

if(HAKO_PDU_RPC_ENABLE_SHM)
  add_executable(hakoniwa_pdu_rpc_bridge_test rpc_bridge_test.cpp ../src/rpc_bridge.cpp)
  target_include_directories(hakoniwa_pdu_rpc_bridge_test PRIVATE ../src)
  target_link_libraries(hakoniwa_pdu_rpc_bridge_test PRIVATE
    ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
  add_test(NAME hakoniwa_pdu_rpc_bridge_test COMMAND hakoniwa_pdu_rpc_bridge_test)
endif()

if(HAKO_PDU_RPC_ENABLE_SHM AND UNIX)
  find_package(Threads REQUIRED)

  get_target_property(_hako_shakoc_type hakoniwa-core::shakoc TYPE)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_READELF AND _hako_shakoc_type STREQUAL "SHARED_LIBRARY")
    foreach(target IN ITEMS hakoniwa_pdu_rpc_shared rpc-bridge)
      add_test(NAME ${target}_shm_core_linkage
        COMMAND ${CMAKE_COMMAND}
          "-DREADELF=${CMAKE_READELF}"
          "-DBINARY=$<TARGET_FILE:${target}>"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/shm_core_linkage.cmake")
    endforeach()
  endif()

  add_executable(hakoniwa_pdu_shm_integration_conductor shm_integration_conductor.cpp)
  target_link_libraries(hakoniwa_pdu_shm_integration_conductor PRIVATE hakoniwa-core::conductor Threads::Threads)

  add_executable(hakoniwa_pdu_shm_integration_server shm_integration_server.cpp)
  target_link_libraries(hakoniwa_pdu_shm_integration_server PRIVATE hakoniwa-core::shakoc Threads::Threads)

  add_executable(hakoniwa_pdu_shm_integration_client shm_integration_client.cpp)
  target_link_libraries(hakoniwa_pdu_shm_integration_client PRIVATE
    ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY}
    hakoniwa-core::shakoc
    Threads::Threads)

  add_executable(hakoniwa_pdu_shm_integration_direct_client shm_integration_direct_client.cpp)
  target_link_libraries(hakoniwa_pdu_shm_integration_direct_client PRIVATE hakoniwa-core::shakoc Threads::Threads)

  add_executable(hakoniwa_pdu_shm_c_api_client c_rpc_shm_integration_client.cpp)
  target_link_libraries(hakoniwa_pdu_shm_c_api_client PRIVATE hakoniwa_pdu_rpc_shared Threads::Threads)

  function(hako_add_shm_core_pro_test name scenario timeout)
    add_test(NAME ${name}
      COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/shm_core_pro_integration.bash
        $<TARGET_FILE:hakoniwa_pdu_shm_integration_conductor>
        $<TARGET_FILE:hakoniwa_pdu_shm_integration_server>
        $<TARGET_FILE:hakoniwa_pdu_shm_integration_client>
        $<TARGET_FILE:hakoniwa_pdu_shm_integration_direct_client>
        $<TARGET_FILE_DIR:hakoniwa-core::shakoc>
        ${scenario})
    set_tests_properties(${name} PROPERTIES
      TIMEOUT ${timeout}
      RUN_SERIAL TRUE
      LABELS "integration;shm")
  endfunction()

  hako_add_shm_core_pro_test(hakoniwa_pdu_shm_core_pro_ok ok 90)
  hako_add_shm_core_pro_test(hakoniwa_pdu_shm_core_pro_request_body_offset request-body-offset 90)
  hako_add_shm_core_pro_test(hakoniwa_pdu_shm_core_pro_s2a_compare compare 120)
  hako_add_shm_core_pro_test(hakoniwa_pdu_shm_core_pro_s2b_500_calls calls500 180)
  hako_add_shm_core_pro_test(hakoniwa_pdu_shm_core_pro_s2c_busy busy 120)
  hako_add_shm_core_pro_test(hakoniwa_pdu_shm_core_pro_s2d_timeout_cancel timeout 120)
  hako_add_shm_core_pro_test(hakoniwa_pdu_shm_core_pro_s2e_time_advance time 120)
  hako_add_shm_core_pro_test(hakoniwa_pdu_shm_core_pro_s2f_shared_asset multi 120)
  hako_add_shm_core_pro_test(hakoniwa_pdu_shm_core_pro_s2g_restart restart 150)
  add_test(NAME hakoniwa_pdu_rpc_c_api_shm_test
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/shm_core_pro_integration.bash
      $<TARGET_FILE:hakoniwa_pdu_shm_integration_conductor>
      $<TARGET_FILE:hakoniwa_pdu_shm_integration_server>
      $<TARGET_FILE:hakoniwa_pdu_shm_c_api_client>
      $<TARGET_FILE:hakoniwa_pdu_shm_integration_direct_client>
      $<TARGET_FILE_DIR:hakoniwa-core::shakoc> c-api)
  set_tests_properties(hakoniwa_pdu_rpc_c_api_shm_test PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)

  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_executable(hakoniwa_pdu_rpc_bridge_integration_client rpc_bridge_integration_client.cpp)
  target_link_libraries(hakoniwa_pdu_rpc_bridge_integration_client PRIVATE
    ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} Threads::Threads)
  foreach(mode IN ITEMS mux four-port four-port-mux)
    add_test(NAME hakoniwa_pdu_rpc_bridge_${mode}_integration
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/rpc_bridge_transport_integration.py
        $<TARGET_FILE:hakoniwa_pdu_shm_integration_conductor>
        $<TARGET_FILE:hakoniwa_pdu_shm_integration_server>
        $<TARGET_FILE:rpc-bridge>
        $<TARGET_FILE:hakoniwa_pdu_rpc_bridge_integration_client>
        $<TARGET_FILE_DIR:hakoniwa-core::shakoc>
        ${mode})
    set_tests_properties(hakoniwa_pdu_rpc_bridge_${mode}_integration PROPERTIES
      TIMEOUT 120 RUN_SERIAL TRUE LABELS "integration;shm;bridge")
  endforeach()
endif()

function(hako_pdu_rpc_stage_windows_test_dlls target)
  if(NOT WIN32)
    return()
  endif()

  # CTest does not inherit the DLL discovery performed by the Python package.
  # Stage the runtime DLLs beside each test executable so Windows follows its
  # normal application-directory lookup without modifying PATH globally.
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      $<TARGET_FILE:hakoniwa_pdu_rpc_shared>
      $<TARGET_FILE_DIR:${target}>
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      $<TARGET_FILE:hakoniwa_pdu_endpoint::hakoniwa_pdu_endpoint>
      $<TARGET_FILE_DIR:${target}>
    VERBATIM
  )
endfunction()

add_executable(hakoniwa_pdu_action_configuration_test
  action_configuration_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_configuration_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
target_include_directories(hakoniwa_pdu_action_configuration_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../src"
)
target_compile_definitions(hakoniwa_pdu_action_configuration_test PRIVATE
  ACTION_CONFIG_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../config/sample/action.json"
)
add_test(NAME hakoniwa_pdu_action_configuration_test COMMAND hakoniwa_pdu_action_configuration_test)
set_tests_properties(hakoniwa_pdu_action_configuration_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_server_state_machine_test
  action_server_state_machine_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_server_state_machine_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_action_server_state_machine_test COMMAND hakoniwa_pdu_action_server_state_machine_test)
set_tests_properties(hakoniwa_pdu_action_server_state_machine_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_services_server_goal_instance_test
  action_services_server_goal_instance_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_services_server_goal_instance_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
target_compile_definitions(hakoniwa_pdu_action_services_server_goal_instance_test PRIVATE
  ACTION_CONFIG_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_resolved.json"
  ACTION_SERVER_CONTAINER_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_server_container.json"
  ACTION_SERVER_ENDPOINT_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_server_endpoint.json"
)
add_test(NAME hakoniwa_pdu_action_services_server_goal_instance_test COMMAND hakoniwa_pdu_action_services_server_goal_instance_test)
set_tests_properties(hakoniwa_pdu_action_services_server_goal_instance_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_client_state_machine_test
  action_client_state_machine_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_client_state_machine_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_action_client_state_machine_test COMMAND hakoniwa_pdu_action_client_state_machine_test)
set_tests_properties(hakoniwa_pdu_action_client_state_machine_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_services_client_goal_instance_test
  action_services_client_goal_instance_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_services_client_goal_instance_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
target_compile_definitions(hakoniwa_pdu_action_services_client_goal_instance_test PRIVATE
  ACTION_CONFIG_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_resolved.json"
  ACTION_CLIENT_CONTAINER_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_client_container.json"
)
add_test(NAME hakoniwa_pdu_action_services_client_goal_instance_test COMMAND hakoniwa_pdu_action_services_client_goal_instance_test)
set_tests_properties(hakoniwa_pdu_action_services_client_goal_instance_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_server_initialization_test
  action_server_initialization_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_server_initialization_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
target_include_directories(hakoniwa_pdu_action_server_initialization_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../src"
)
target_compile_definitions(hakoniwa_pdu_action_server_initialization_test PRIVATE
  ACTION_SERVER_ENDPOINT_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_server_endpoint.json"
)
add_test(NAME hakoniwa_pdu_action_server_initialization_test COMMAND hakoniwa_pdu_action_server_initialization_test)
set_tests_properties(hakoniwa_pdu_action_server_initialization_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_goal_response_transaction_test
  action_goal_response_transaction_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_goal_response_transaction_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
target_include_directories(hakoniwa_pdu_action_goal_response_transaction_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../src"
)
target_compile_definitions(hakoniwa_pdu_action_goal_response_transaction_test PRIVATE
  ACTION_SERVER_ENDPOINT_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_server_endpoint.json"
)
add_test(NAME hakoniwa_pdu_action_goal_response_transaction_test COMMAND hakoniwa_pdu_action_goal_response_transaction_test)
set_tests_properties(hakoniwa_pdu_action_goal_response_transaction_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_cancel_response_serialization_test
  action_cancel_response_serialization_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_cancel_response_serialization_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
target_include_directories(hakoniwa_pdu_action_cancel_response_serialization_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../src"
)
target_compile_definitions(hakoniwa_pdu_action_cancel_response_serialization_test PRIVATE
  ACTION_SERVER_ENDPOINT_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_server_endpoint.json"
)
add_test(NAME hakoniwa_pdu_action_cancel_response_serialization_test COMMAND hakoniwa_pdu_action_cancel_response_serialization_test)
set_tests_properties(hakoniwa_pdu_action_cancel_response_serialization_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_client_endpoint_test
  action_client_endpoint_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_client_endpoint_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
target_include_directories(hakoniwa_pdu_action_client_endpoint_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../src"
)
target_compile_definitions(hakoniwa_pdu_action_client_endpoint_test PRIVATE
  ACTION_CLIENT_ENDPOINT_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_server_endpoint.json"
)
add_test(NAME hakoniwa_pdu_action_client_endpoint_test COMMAND hakoniwa_pdu_action_client_endpoint_test)
set_tests_properties(hakoniwa_pdu_action_client_endpoint_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_packet_codec_test
  action_packet_codec_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_packet_codec_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_action_packet_codec_test COMMAND hakoniwa_pdu_action_packet_codec_test)
set_tests_properties(hakoniwa_pdu_action_packet_codec_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_tcp_e2e_test
  action_tcp_e2e_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_tcp_e2e_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
target_compile_definitions(hakoniwa_pdu_action_tcp_e2e_test PRIVATE
  ACTION_TCP_CONFIG_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_resolved.json"
  ACTION_TCP_ENDPOINTS_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_tcp_e2e/endpoints.json"
)
add_test(NAME hakoniwa_pdu_action_tcp_e2e_test COMMAND hakoniwa_pdu_action_tcp_e2e_test)
set_tests_properties(hakoniwa_pdu_action_tcp_e2e_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_mux_server_test
  action_mux_server_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_mux_server_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
target_compile_definitions(hakoniwa_pdu_action_mux_server_test PRIVATE
  ACTION_MUX_CONFIG_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_resolved.json"
  ACTION_MUX_CLIENT_ENDPOINTS_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_mux_e2e/endpoints.json"
  ACTION_MUX_SERVER_ENDPOINT_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_mux_e2e/server_endpoint.json"
)
add_test(NAME hakoniwa_pdu_action_mux_server_test COMMAND hakoniwa_pdu_action_mux_server_test)
set_tests_properties(hakoniwa_pdu_action_mux_server_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_c_api_mux_server_test
  c_action_mux_server_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_c_api_mux_server_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
target_compile_definitions(hakoniwa_pdu_action_c_api_mux_server_test PRIVATE
  ACTION_C_MUX_CONFIG_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_resolved.json"
  ACTION_C_MUX_CLIENT_ENDPOINTS_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_mux_e2e/endpoints.json"
  ACTION_C_MUX_SERVER_ENDPOINT_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_mux_e2e/server_endpoint.json"
)
add_test(NAME hakoniwa_pdu_action_c_api_mux_server_test COMMAND hakoniwa_pdu_action_c_api_mux_server_test)
set_tests_properties(hakoniwa_pdu_action_c_api_mux_server_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_c_api_tcp_e2e_test
  c_action_tcp_e2e_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_action_c_api_tcp_e2e_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
target_compile_definitions(hakoniwa_pdu_action_c_api_tcp_e2e_test PRIVATE
  ACTION_C_TCP_CONFIG_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_resolved.json"
  ACTION_C_TCP_ENDPOINTS_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/configs/action_c_tcp_e2e/endpoints.json"
)
add_test(NAME hakoniwa_pdu_action_c_api_tcp_e2e_test COMMAND hakoniwa_pdu_action_c_api_tcp_e2e_test)
set_tests_properties(hakoniwa_pdu_action_c_api_tcp_e2e_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_action_c_api_header_test
  c_action_header_contract_test.c
)
target_link_libraries(hakoniwa_pdu_action_c_api_header_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY})
set_target_properties(hakoniwa_pdu_action_c_api_header_test PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME hakoniwa_pdu_action_c_api_header_test COMMAND hakoniwa_pdu_action_c_api_header_test)
set_tests_properties(hakoniwa_pdu_action_c_api_header_test PROPERTIES TIMEOUT 30)

add_executable(hakoniwa_pdu_rpc_basic_test
  rpc_basic_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_rpc_basic_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_rpc_basic_test COMMAND hakoniwa_pdu_rpc_basic_test)
set_tests_properties(hakoniwa_pdu_rpc_basic_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)

add_executable(hakoniwa_pdu_rpc_mux_server_test
  rpc_mux_server_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_rpc_mux_server_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_rpc_mux_server_test COMMAND hakoniwa_pdu_rpc_mux_server_test)
set_tests_properties(hakoniwa_pdu_rpc_mux_server_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)

add_executable(hakoniwa_pdu_rpc_c_api_mux_server_test
  c_rpc_mux_server_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_rpc_c_api_mux_server_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_rpc_c_api_mux_server_test COMMAND hakoniwa_pdu_rpc_c_api_mux_server_test)
set_tests_properties(hakoniwa_pdu_rpc_c_api_mux_server_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)

# C API parity test for the same two basic contracts. It remains a native
# contract test and therefore links the static RPC target as well.
add_executable(hakoniwa_pdu_rpc_c_api_basic_test
  c_rpc_basic_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_rpc_c_api_basic_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_rpc_c_api_basic_test COMMAND hakoniwa_pdu_rpc_c_api_basic_test)
set_tests_properties(hakoniwa_pdu_rpc_c_api_basic_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)

add_executable(hakoniwa_pdu_rpc_infinite_wait_test
  rpc_infinite_wait_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_rpc_infinite_wait_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_rpc_infinite_wait_test COMMAND hakoniwa_pdu_rpc_infinite_wait_test)
set_tests_properties(hakoniwa_pdu_rpc_infinite_wait_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)

add_executable(hakoniwa_pdu_rpc_c_api_infinite_wait_test
  c_rpc_infinite_wait_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_rpc_c_api_infinite_wait_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_rpc_c_api_infinite_wait_test COMMAND hakoniwa_pdu_rpc_c_api_infinite_wait_test)
set_tests_properties(hakoniwa_pdu_rpc_c_api_infinite_wait_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)

add_executable(hakoniwa_pdu_rpc_timeout_cancel_test
  rpc_timeout_cancel_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_rpc_timeout_cancel_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_rpc_timeout_cancel_test COMMAND hakoniwa_pdu_rpc_timeout_cancel_test)
set_tests_properties(hakoniwa_pdu_rpc_timeout_cancel_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)

add_executable(hakoniwa_pdu_rpc_c_api_timeout_cancel_test
  c_rpc_timeout_cancel_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_rpc_c_api_timeout_cancel_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_rpc_c_api_timeout_cancel_test COMMAND hakoniwa_pdu_rpc_c_api_timeout_cancel_test)
set_tests_properties(hakoniwa_pdu_rpc_c_api_timeout_cancel_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)

add_executable(hakoniwa_pdu_rpc_cancel_race_test
  rpc_cancel_race_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_rpc_cancel_race_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_rpc_cancel_race_test COMMAND hakoniwa_pdu_rpc_cancel_race_test)
set_tests_properties(hakoniwa_pdu_rpc_cancel_race_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)

add_executable(hakoniwa_pdu_rpc_c_api_cancel_race_test
  c_rpc_cancel_race_contract_test.cpp
)
target_link_libraries(hakoniwa_pdu_rpc_c_api_cancel_race_test PRIVATE ${HAKO_PDU_RPC_NATIVE_CONTRACT_LIBRARY} GTest::gtest_main)
add_test(NAME hakoniwa_pdu_rpc_c_api_cancel_race_test COMMAND hakoniwa_pdu_rpc_c_api_cancel_race_test)
set_tests_properties(hakoniwa_pdu_rpc_c_api_cancel_race_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)

set(HAKO_PDU_RPC_NATIVE_CONTRACT_TARGETS
  hakoniwa_pdu_action_configuration_test
  hakoniwa_pdu_action_server_state_machine_test
  hakoniwa_pdu_action_services_server_goal_instance_test
  hakoniwa_pdu_action_client_state_machine_test
  hakoniwa_pdu_action_server_initialization_test
  hakoniwa_pdu_action_goal_response_transaction_test
  hakoniwa_pdu_action_cancel_response_serialization_test
  hakoniwa_pdu_action_client_endpoint_test
  hakoniwa_pdu_action_packet_codec_test
  hakoniwa_pdu_action_mux_server_test
  hakoniwa_pdu_action_c_api_mux_server_test
  hakoniwa_pdu_rpc_basic_test
  hakoniwa_pdu_rpc_mux_server_test
  hakoniwa_pdu_rpc_c_api_mux_server_test
  hakoniwa_pdu_rpc_c_api_basic_test
  hakoniwa_pdu_rpc_infinite_wait_test
  hakoniwa_pdu_rpc_c_api_infinite_wait_test
  hakoniwa_pdu_rpc_timeout_cancel_test
  hakoniwa_pdu_rpc_c_api_timeout_cancel_test
  hakoniwa_pdu_rpc_cancel_race_test
  hakoniwa_pdu_rpc_c_api_cancel_race_test
)

foreach(target IN LISTS HAKO_PDU_RPC_NATIVE_CONTRACT_TARGETS)
  hako_pdu_rpc_stage_windows_test_dlls(${target})
endforeach()

# Give the cross-platform build driver one stable CMake target instead of
# forwarding a long list of project targets to the native generator.  In
# particular, Visual Studio/MSBuild does not provide the same reliable
# multi-target command-line boundary as Make and Ninja.
add_custom_target(hakoniwa_pdu_rpc_reviewed_tests DEPENDS
  hakoniwa_pdu_rpc_basic_test
  hakoniwa_pdu_rpc_infinite_wait_test
  hakoniwa_pdu_rpc_timeout_cancel_test
  hakoniwa_pdu_rpc_cancel_race_test
  hakoniwa_pdu_action_configuration_test
  hakoniwa_pdu_action_server_state_machine_test
  hakoniwa_pdu_action_services_server_goal_instance_test
  hakoniwa_pdu_action_client_state_machine_test
  hakoniwa_pdu_action_services_client_goal_instance_test
  hakoniwa_pdu_action_server_initialization_test
  hakoniwa_pdu_action_goal_response_transaction_test
  hakoniwa_pdu_action_cancel_response_serialization_test
  hakoniwa_pdu_action_client_endpoint_test
  hakoniwa_pdu_action_packet_codec_test
  hakoniwa_pdu_action_tcp_e2e_test
  hakoniwa_pdu_action_mux_server_test
  hakoniwa_pdu_action_c_api_mux_server_test
  hakoniwa_pdu_action_c_api_header_test
  hakoniwa_pdu_action_c_api_tcp_e2e_test
)
