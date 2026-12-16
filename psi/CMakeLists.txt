set(SOURCES
    src/psi/shared/os_lease.cpp
    src/psi/shared/os_mutex.cpp
    src/psi/shared/os_signal.cpp
    src/psi/shared/ipc/ChannelSegment.cpp
    src/psi/shared/ipc/Maintenance.cpp
    src/psi/shared/ipc/client/ClientIPC.cpp
    src/psi/shared/ipc/server/ServerIPCBase.cpp
    src/psi/shared/ipc/IPCTemplates.cpp
    src/psi/shared/sm_managers.cpp
)

set (target_lib "psi-shared")

add_library(${target_lib} STATIC ${SOURCES})
add_library(psi::shared ALIAS ${target_lib})

target_include_directories(${target_lib}
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

psi_config_target(${target_lib})

# The same library built for the other configurations of ipc_config.h (IPCConfig_32K,
# IPCConfig_1M). A program that links one is compiled with its definition through the target.
function(psi_shared_config_library name definition)
    add_library(${name} STATIC ${SOURCES})
    target_include_directories(${name}
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(${name} PUBLIC ${definition})
    psi_config_target(${name})
    psi_link(${name} ${PSI_MODULE_DEPS})
    set_property(GLOBAL APPEND PROPERTY PSI_META_EXTRA_EXPORT_LIBS ${name})
endfunction()

set(target_lib_32k "psi-shared-32k")
psi_shared_config_library(${target_lib_32k} PSI_IPC_CONFIG_32K)
add_library(psi::shared-32k ALIAS ${target_lib_32k})

set(target_lib_1m "psi-shared-1m")
psi_shared_config_library(${target_lib_1m} PSI_IPC_CONFIG_1M)
add_library(psi::shared-1m ALIAS ${target_lib_1m})

set(TEST_SRC
    tests/ByteRing_Tests.cpp
    tests/CallSpace_Tests.cpp
    tests/CallbackSpace_Tests.cpp
    tests/EventRingBuffer_Tests.cpp
    tests/EventSpace_Tests.cpp
    tests/IPCCall_Tests.cpp
    tests/IPCClientServer_Tests.cpp
    tests/IPCLimits_Tests.cpp
    tests/IPCRestart_Tests.cpp
    tests/IPCScaling_Tests.cpp
    tests/SerializeDeserialize_Tests.cpp
)
psi_make_tests("Shared" "${TEST_SRC}" "${target_lib}")
if(TARGET PSI_TEST_Shared)
    # IPCRestart_Tests uses psi::Mutex, which is not part of the public headers.
    target_include_directories(PSI_TEST_Shared PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
endif()

# The limits of the other configurations, each against the library built for it.
psi_make_tests("Shared_32K" "tests/IPCLimits_Tests.cpp" "${target_lib_32k}")
psi_make_tests("Shared_1M" "tests/IPCLimits_Tests.cpp" "${target_lib_1m}")

set(EXAMPLE_SRC_1.0
    examples/1.0_Simple_SharedMemory/EntryPoint.cpp
)
psi_make_examples("1.0_Simple_SharedMemory" "${EXAMPLE_SRC_1.0}" "${target_lib}")

# IPC throughput benchmark (examples/2.0_IPC_Benchmark/README.md).
set(EXAMPLE_SRC_2.0
    examples/2.0_IPC_Benchmark/EntryPoint.cpp
)
psi_make_examples("2.0_IPC_Benchmark" "${EXAMPLE_SRC_2.0}" "${target_lib}")
psi_make_examples("3.0_IPC_Objects" "examples/3.0_IPC_Objects/EntryPoint.cpp" "${target_lib}")
if(TARGET PSI_EXAMPLE_2.0_IPC_Benchmark)
    # The "micro" mode measures psi::Mutex and psi::Signal, which are not public headers.
    target_include_directories(PSI_EXAMPLE_2.0_IPC_Benchmark PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

    psi_make_examples("2.0_IPC_Benchmark_32K" "${EXAMPLE_SRC_2.0}" "${target_lib_32k}")
    target_include_directories(PSI_EXAMPLE_2.0_IPC_Benchmark_32K PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    psi_make_examples("2.0_IPC_Benchmark_1M" "${EXAMPLE_SRC_2.0}" "${target_lib_1m}")
    target_include_directories(PSI_EXAMPLE_2.0_IPC_Benchmark_1M PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

    # The same benchmark with other space sizes. The configuration is a compile-time choice
    # (PSI_IPC_CONFIG) that the library is built with too, so each variant compiles the
    # library sources itself instead of linking psi-shared.
    function(psi_shared_benchmark_variant name call_space callback_space event_space)
        set(_target PSI_EXAMPLE_2.0_IPC_Benchmark_${name})
        add_executable(${_target} ${EXAMPLE_SRC_2.0} ${SOURCES})
        psi_config_target(${_target})
        target_include_directories(${_target} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_compile_definitions(${_target} PRIVATE
            PSI_BENCH_CALL_SPACE=${call_space}
            PSI_BENCH_CALLBACK_SPACE=${callback_space}
            PSI_BENCH_EVENT_SPACE=${event_space}
        )
        set(_config_header ${CMAKE_CURRENT_SOURCE_DIR}/examples/2.0_IPC_Benchmark/BenchConfig.h)
        if(MSVC)
            target_compile_options(${_target} PRIVATE /FI${_config_header})
        else()
            target_compile_options(${_target} PRIVATE -include ${_config_header})
        endif()
        psi_link(${_target} ${PSI_MODULE_DEPS})
    endfunction()

    psi_shared_benchmark_variant(Q2048_D512 CallSpace_Q_2048_D_512 CallbackSpace_Q_2048_D_512 EventSpace_Default)
    psi_shared_benchmark_variant(Q1024_D2048 CallSpace_Q_1024_D_2048 CallbackSpace_Q_1024_D_2048 EventSpace_Default)
    psi_shared_benchmark_variant(Q2048_D2048_C64 CallSpace_Q_2048_D_2048 CallbackSpace_Q_2048_D_2048 EventSpace_C_64)
endif()
