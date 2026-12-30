cmake_minimum_required(VERSION 3.24)
project(Egalis VERSION 0.1.0 LANGUAGES CXX)

add_library(egalis_build_options INTERFACE)
target_compile_features(egalis_build_options INTERFACE cxx_std_20)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
  target_compile_options(egalis_build_options INTERFACE /W4 /permissive-)
else()
  target_compile_options(egalis_build_options INTERFACE -Wall -Wextra -Wpedantic)
endif()
option(EGALIS_ENABLE_SANITIZERS "Enable ASan and UBSan on supported Unix toolchains" OFF)
if(EGALIS_ENABLE_SANITIZERS)
  if(WIN32 OR NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    message(FATAL_ERROR "Sanitizer builds require a supported Unix GCC/Clang toolchain")
  endif()
  target_compile_options(egalis_build_options INTERFACE
    -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
  target_link_options(egalis_build_options INTERFACE -fsanitize=address,undefined)
endif()

add_library(egalis_kv src/kv/command.cpp)
target_include_directories(egalis_kv PUBLIC include)
target_link_libraries(egalis_kv PUBLIC egalis_build_options)
add_library(egalis_raft src/raft/core.cpp src/raft/client.cpp src/raft/codec.cpp src/raft/wire.cpp)
target_link_libraries(egalis_raft PUBLIC egalis_kv)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(egalis_raft PRIVATE src/raft/wal.cpp src/raft/loopback.cpp)
  add_executable(egalis_loopback src/raft/loopback_main.cpp)
  target_link_libraries(egalis_loopback PRIVATE egalis_raft)

  # Compile a separate instrumented transport for the benchmark only.
  find_package(Threads REQUIRED)
  add_executable(er07_benchmark bench/benchmark.cpp src/raft/loopback.cpp)
  target_include_directories(er07_benchmark PRIVATE bench)
  target_compile_definitions(er07_benchmark PRIVATE EGALIS_PROFILE_LOOPBACK)
  target_link_libraries(er07_benchmark PRIVATE egalis_raft Threads::Threads)
  target_link_options(er07_benchmark PRIVATE -Wl,--wrap=fsync)
  # Keep A and normal targets intact. No archive containing plain WAL
  # or loopback objects is linked into B or B+.
  add_library(er10_shared STATIC src/raft/core.cpp src/raft/client.cpp
    src/raft/codec.cpp src/raft/wire.cpp)
  target_link_libraries(er10_shared PUBLIC egalis_kv)
  foreach(variant IN ITEMS profile plus)
    add_executable(er10_${variant} bench/benchmark.cpp src/raft/loopback.cpp src/raft/wal.cpp)
    target_include_directories(er10_${variant} PRIVATE bench)
    target_compile_definitions(er10_${variant} PRIVATE EGALIS_PROFILE_LOOPBACK EGALIS_ER10)
    target_link_libraries(er10_${variant} PRIVATE er10_shared Threads::Threads)
    target_link_options(er10_${variant} PRIVATE -Wl,--wrap=fsync
      "-Wl,-Map,$<TARGET_FILE:er10_${variant}>.map")
  endforeach()
  target_compile_definitions(er10_plus PRIVATE EGALIS_ER10_PROBE)
endif()

add_library(egalis_foundation
  src/protocol/types.cpp src/protocol/messages.cpp src/protocol/events.cpp
  src/protocol/replica.cpp src/protocol/dependencies.cpp src/protocol/instance_allocator.cpp
  src/protocol/preaccept.cpp)
target_include_directories(egalis_foundation PUBLIC include)
target_link_libraries(egalis_foundation PUBLIC egalis_kv)
add_library(egalis_schedule src/sim/scheduler.cpp src/sim/random.cpp src/sim/trace.cpp)
target_include_directories(egalis_schedule PUBLIC include)
target_link_libraries(egalis_schedule PUBLIC egalis_build_options)
add_library(egalis_sim src/sim/network.cpp src/sim/network_faults.cpp src/sim/replica_endpoint.cpp)
target_link_libraries(egalis_sim PUBLIC egalis_foundation egalis_schedule)

include(CTest)
if(BUILD_TESTING)
  find_package(GTest 1.15 CONFIG QUIET)
  if(NOT GTest_FOUND)
    include(FetchContent)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_Declare(googletest
      GIT_REPOSITORY https://github.com/google/googletest.git
      GIT_TAG b514bdc898e2951020cbdca1304b75f5950d1f59
      GIT_SHALLOW FALSE)
    FetchContent_MakeAvailable(googletest)
  endif()
  add_executable(egalis_build_contract tests/build_contract_test.cpp)
  target_link_libraries(egalis_build_contract PRIVATE egalis_build_options GTest::gtest_main)
  include(GoogleTest)
  add_executable(egalis_raft_tests tests/unit/raft_test.cpp)
  target_link_libraries(egalis_raft_tests PRIVATE egalis_raft GTest::gtest_main)
  gtest_discover_tests(egalis_raft_tests)
  add_library(egalis_history tests/support/history.cpp)
  target_include_directories(egalis_history PUBLIC tests/support include)
  target_link_libraries(egalis_history PUBLIC egalis_build_options)
  add_executable(egalis_client_tests tests/unit/raft_client_test.cpp tests/unit/history_test.cpp
    tests/unit/raft_recovery_test.cpp tests/unit/raft_codec_test.cpp tests/unit/raft_wire_test.cpp)
  target_link_libraries(egalis_client_tests PRIVATE egalis_raft egalis_history GTest::gtest_main)
  gtest_discover_tests(egalis_client_tests)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(er05_integration tests/simulation/raft_process.cpp)
    target_link_libraries(er05_integration PRIVATE egalis_raft egalis_history)
    add_dependencies(er05_integration egalis_loopback)
    add_test(NAME er05_integration COMMAND er05_integration $<TARGET_FILE:egalis_loopback>)
    set_tests_properties(er05_integration PROPERTIES TIMEOUT 180 LABELS integration RUN_SERIAL TRUE)
    add_executable(er06_integration tests/simulation/multi_process.cpp)
    target_link_libraries(er06_integration PRIVATE egalis_raft egalis_history)
    target_link_options(er06_integration PRIVATE -Wl,--wrap=connect)
    add_dependencies(er06_integration egalis_loopback)
    add_test(NAME er06_integration COMMAND er06_integration $<TARGET_FILE:egalis_loopback>)
    set_tests_properties(er06_integration PROPERTIES TIMEOUT 120 LABELS integration RUN_SERIAL TRUE)
    add_executable(egalis_wal_tests tests/unit/raft_wal_test.cpp)
    target_link_libraries(egalis_wal_tests PRIVATE egalis_raft egalis_history GTest::gtest_main)
    target_link_options(egalis_wal_tests PRIVATE -Wl,--wrap=fsync)
    gtest_discover_tests(egalis_wal_tests PROPERTIES TIMEOUT 60)
    add_executable(er10_publication_tests tests/unit/publication_test.cpp src/raft/wal.cpp)
    target_compile_definitions(er10_publication_tests PRIVATE EGALIS_ER10)
    target_include_directories(er10_publication_tests PRIVATE bench)
    target_link_libraries(er10_publication_tests PRIVATE er10_shared GTest::gtest_main)
    target_link_options(er10_publication_tests PRIVATE -Wl,--wrap=fsync -Wl,--wrap=write)
    gtest_discover_tests(er10_publication_tests)
    add_executable(er10_transport_tests tests/unit/profile_transport_test.cpp src/raft/wal.cpp)
    target_compile_definitions(er10_transport_tests PRIVATE EGALIS_ER10 EGALIS_ER10_FIXTURE)
    target_include_directories(er10_transport_tests PRIVATE bench)
    target_link_libraries(er10_transport_tests PRIVATE er10_shared GTest::gtest_main)
    target_link_options(er10_transport_tests PRIVATE -Wl,--wrap=bind -Wl,--wrap=connect -Wl,--wrap=send)
    gtest_discover_tests(er10_transport_tests)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME er10_readiness COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/bench/test_readiness.py)
    add_test(NAME er10_quorum COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/bench/test_quorum.py)
    add_test(NAME er10_linkage COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_SOURCE_DIR}/bench/test_link.py ${CMAKE_NM}
      $<TARGET_FILE:egalis_loopback> $<TARGET_FILE:er07_benchmark>
      $<TARGET_FILE:er10_profile> $<TARGET_FILE:er10_plus>)
  endif()
  execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    OUTPUT_VARIABLE raft_revision OUTPUT_STRIP_TRAILING_WHITESPACE)
  add_executable(egalis_raft_sim_tests tests/simulation/raft_test.cpp
    tests/simulation/multi_test.cpp tests/support/raft_sim.cpp)
  target_compile_definitions(egalis_raft_sim_tests PRIVATE RAFT_REVISION="${raft_revision}"
    RAFT_FIXTURE="${CMAKE_SOURCE_DIR}/tests/simulation/raft_failure.trace")
  target_link_libraries(egalis_raft_sim_tests PRIVATE egalis_raft egalis_history egalis_schedule GTest::gtest_main)
  gtest_discover_tests(egalis_raft_sim_tests)
  gtest_discover_tests(egalis_build_contract)
  add_executable(er10_observation_tests tests/unit/observe_test.cpp tests/unit/timing_test.cpp
    tests/unit/storage_interval_test.cpp tests/unit/transition_timing_test.cpp tests/unit/correlation_test.cpp tests/unit/capture_test.cpp)
  target_include_directories(er10_observation_tests PRIVATE bench include)
  target_link_libraries(er10_observation_tests PRIVATE egalis_build_options GTest::gtest_main)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(er10_observation_tests PRIVATE tests/unit/probe_test.cpp)
  endif()
  gtest_discover_tests(er10_observation_tests)
  add_executable(egalis_unit_tests
    tests/unit/types_test.cpp tests/unit/command_test.cpp tests/unit/messages_test.cpp
    tests/unit/events_test.cpp tests/unit/replica_test.cpp tests/unit/dependencies_test.cpp
    tests/unit/submission_test.cpp tests/unit/preaccept_test.cpp)
  target_link_libraries(egalis_unit_tests PRIVATE egalis_foundation GTest::gtest_main)
  gtest_discover_tests(egalis_unit_tests)
  add_executable(egalis_sim_tests tests/simulation/scheduler_test.cpp tests/simulation/network_test.cpp
                                tests/simulation/trace_test.cpp tests/simulation/faults_test.cpp
                                tests/simulation/replica_endpoint_test.cpp
                                tests/simulation/dependencies_test.cpp tests/simulation/preaccept_test.cpp)
  target_link_libraries(egalis_sim_tests PRIVATE egalis_sim GTest::gtest_main)
  gtest_discover_tests(egalis_sim_tests)
endif()
