cmake_minimum_required(VERSION 3.18)
project(AIOS VERSION 0.10.0 LANGUAGES C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
# Every test is bounded, including those that set no limit of their own.
set(DART_TESTING_TIMEOUT 300)
include(CTest)
find_package(Threads REQUIRED)
set(AIOS_CORE_SOURCES
  src/core/governor.c
  src/core/authority.c
  src/core/registry.c
  src/core/fms.c
  src/core/controller.c
  src/core/admission.c
  src/core/ledger.c
  src/core/extent.c
  src/core/memory.c
  src/core/resource.c
  src/core/context.c
  src/core/control.c
  src/core/async.c
  src/core/exchange.c
  src/core/pool.c
  src/core/device.c
  src/core/device_policy.c
  src/core/device_memory.c
  src/core/device_queue.c
  src/core/device_fence.c
  src/core/simulated.c
  src/core/link.c
  src/core/workload.c
  src/core/physical.c
  src/core/breaker.c
  src/core/codec.c
  src/core/relevance.c
  src/core/session.c
)
add_library(aios_core STATIC ${AIOS_CORE_SOURCES})
target_include_directories(aios_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(MSVC)
  target_compile_options(aios_core PRIVATE /W4)
else()
  target_compile_options(aios_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_library(aios_posix STATIC src/platform/posix/platform_posix.c
  src/platform/posix/threads_posix.c src/platform/posix/memory_posix.c)
target_link_libraries(aios_posix PUBLIC aios_core Threads::Threads)
if(NOT MSVC)
  target_compile_options(aios_posix PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
set(AIOS_WARNINGS)
if(NOT MSVC)
  set(AIOS_WARNINGS -Wall -Wextra -Wpedantic -Werror)
endif()

# Host collector arithmetic and parsing: pure C, built on every platform.
add_library(aios_host_normalize STATIC
  src/platform/common/host_math.c
  src/platform/linux/linux_parse.c
  src/platform/darwin/darwin_normalize.c
  src/platform/darwin/darwin_graph.c
  src/platform/common/inventory.c
  src/platform/common/inventory_gpu.c
  src/platform/common/inventory_graphics.c
  src/platform/common/inventory_text.c
)
target_link_libraries(aios_host_normalize PUBLIC aios_core)
target_compile_options(aios_host_normalize PRIVATE ${AIOS_WARNINGS})

# The host collector itself. Optional: the core never depends on it.
set(AIOS_HOST_SOURCE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(AIOS_HOST_SOURCE src/platform/linux/linux_host.c src/platform/linux/linux_notify.c
    src/platform/linux/linux_topology.c src/platform/linux/linux_process.c src/platform/linux/linux_physical.c
    src/platform/linux/linux_inventory.c src/platform/linux/linux_graphics.c src/platform/linux/linux_drm.c)
  # The queries of the Intel graphics drivers need the kernel's headers for programs, and no
  # library. AUTO: if they are there. Without them the queries answer "not built".
  set(AIOS_NATIVE_DRM AUTO CACHE STRING "Build the queries of the i915 and xe drivers: AUTO, ON or OFF")
  include(CheckCSourceCompiles)
  check_c_source_compiles("#include <drm/i915_drm.h>
#include <drm/xe_drm.h>
int main(void){return DRM_IOCTL_I915_QUERY==0 || DRM_IOCTL_XE_DEVICE_QUERY==0 || sizeof(struct drm_xe_query_topology_mask)!=8;}" AIOS_DRM_HEADERS)
  if(AIOS_NATIVE_DRM STREQUAL "ON" AND NOT AIOS_DRM_HEADERS)
    message(FATAL_ERROR "AIOS_NATIVE_DRM=ON needs drm/i915_drm.h and drm/xe_drm.h of the kernel")
  endif()
  if(AIOS_DRM_HEADERS AND NOT AIOS_NATIVE_DRM STREQUAL "OFF")
    set_source_files_properties(src/platform/linux/linux_drm.c PROPERTIES COMPILE_DEFINITIONS AIOS_NATIVE_DRM=1)
  endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  set(AIOS_HOST_SOURCE src/platform/darwin/darwin_host.c src/platform/darwin/darwin_topology.c
    src/platform/darwin/darwin_inventory.c)
endif()
if(AIOS_HOST_SOURCE)
  add_library(aios_host STATIC ${AIOS_HOST_SOURCE} src/platform/common/host_source.c src/platform/common/topology.c)
  target_link_libraries(aios_host PUBLIC aios_posix aios_host_normalize)
  target_compile_options(aios_host PRIVATE ${AIOS_WARNINGS})
  if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    target_compile_definitions(aios_host PRIVATE _DARWIN_C_SOURCE)
    target_link_libraries(aios_host PUBLIC "-framework IOKit" "-framework CoreFoundation")
  endif()
endif()

# One installable library, its metadata and aiosctl. Off for embedding the sources.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  option(AIOS_PACKAGE "Build libaios and aiosctl for installation" ON)
  if(AIOS_PACKAGE)
    include(cmake/aios_package.cmake)
  endif()
endif()

if(BUILD_TESTING)
  # A second build of the same core sources with a fault-injecting allocator,
  # a publication failure hook and a small registry generation limit.
  add_library(aios_core_faultinject STATIC ${AIOS_CORE_SOURCES})
  target_include_directories(aios_core_faultinject PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_definitions(aios_core_faultinject PRIVATE
    AIOS_CALLOC=aios_test_calloc AIOS_FREE=aios_test_free AIOS_TEST_ALLOCATOR=1
    AIOS_REGISTRY_GENERATION_LIMIT=4u AIOS_RESOURCE_GENERATION_LIMIT=4u
    AIOS_EXCHANGE_GENERATION_LIMIT=4u AIOS_EXCHANGE_SEQUENCE_LIMIT=20u AIOS_LANE_GENERATION_LIMIT=1000u
    AIOS_DEVICE_GENERATION_LIMIT=6u
    AIOS_PUBLISH_FAULT=aios_test_publish_fault)
  target_compile_options(aios_core_faultinject PRIVATE ${AIOS_WARNINGS})

  # aios_add_test(<name> <core library> [extra sources...])
  function(aios_add_test name core)
    add_executable(test_${name} tests/test_${name}.c tests/support/test_platform.c ${ARGN})
    target_include_directories(test_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(test_${name} PRIVATE ${core} Threads::Threads)
    target_compile_options(test_${name} PRIVATE ${AIOS_WARNINGS})
    add_test(NAME ${name} COMMAND test_${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 300)
  endfunction()

  # S0 qualification, kept unmodified as the source-compatibility witness.
  add_executable(aios_qualification tests/test_substrate.c)
  target_link_libraries(aios_qualification PRIVATE aios_posix)
  target_compile_options(aios_qualification PRIVATE ${AIOS_WARNINGS})
  add_test(NAME aios_substrate COMMAND aios_qualification)

  aios_add_test(governor aios_core)
  aios_add_test(fms_policy aios_core)
  aios_add_test(authority aios_core)
  aios_add_test(publication aios_core)
  aios_add_test(registry aios_core)
  aios_add_test(admission aios_core)
  aios_add_test(concurrency aios_core)
  aios_add_test(model aios_core)
  aios_add_test(lanes aios_core)
  aios_add_test(ledger aios_posix tests/support/test_rig.c)
  aios_add_test(graduated aios_core)
  aios_add_test(pool aios_posix tests/support/test_rig.c)
  aios_add_test(pool_stress aios_posix tests/support/test_rig.c)
  aios_add_test(extent aios_core)
  target_include_directories(test_extent PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  aios_add_test(memory aios_posix tests/support/test_rig.c)
  aios_add_test(resource aios_posix tests/support/test_rig.c)
  aios_add_test(scratch aios_posix tests/support/test_rig.c)
  aios_add_test(memory_stress aios_posix tests/support/test_rig.c)
  aios_add_test(control aios_posix tests/support/test_rig.c)
  aios_add_test(async aios_posix tests/support/test_rig.c)
  aios_add_test(async_stress aios_posix tests/support/test_rig.c)
  aios_add_test(integration aios_posix tests/support/test_rig.c)
  aios_add_test(exchange aios_posix tests/support/test_rig.c)
  aios_add_test(exchange_stress aios_posix tests/support/test_rig.c)
  aios_add_test(device aios_posix tests/support/test_rig.c tests/support/device_rig.c)
  foreach(suite device_queue device_policy device_stress heterogeneous)
    aios_add_test(${suite} aios_posix tests/support/test_rig.c tests/support/device_rig.c)
  endforeach()
  aios_add_test(link aios_core)
  aios_add_test(codec aios_core)
  foreach(suite workload workload_stress breaker)
    aios_add_test(${suite} aios_posix tests/support/test_rig.c tests/support/workload_rig.c)
  endforeach()
  aios_add_test(session aios_posix tests/support/test_rig.c tests/support/session_rig.c)
  aios_add_test(abi aios_posix)
  aios_add_test(timing aios_posix)
  aios_add_test(runtime_timing aios_posix)
  aios_add_test(memory_timing aios_posix tests/support/test_rig.c)
  aios_add_test(async_timing aios_posix tests/support/test_rig.c)
  aios_add_test(exchange_timing aios_posix tests/support/test_rig.c)
  aios_add_test(unified aios_posix tests/support/test_rig.c)
  # Alone, so that other suites are not measured with it.
  set_tests_properties(timing runtime_timing memory_timing async_timing exchange_timing unified PROPERTIES RUN_SERIAL ON)
  aios_add_test(adapters aios_core)
  target_link_libraries(test_adapters PRIVATE aios_host_normalize)
  aios_add_test(darwin_inventory aios_host_normalize)
  target_include_directories(test_adapters PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  if(AIOS_HOST_SOURCE)
    aios_add_test(host_smoke aios_host)
    # The documented embedding, against the live host.
    add_executable(aios_example examples/minimal_runtime.c)
    target_link_libraries(aios_example PRIVATE aios_host)
    target_compile_options(aios_example PRIVATE ${AIOS_WARNINGS})
    add_test(NAME example COMMAND aios_example)
    add_executable(aios_example_services examples/services_runtime.c)
    target_link_libraries(aios_example_services PRIVATE aios_host)
    target_compile_options(aios_example_services PRIVATE ${AIOS_WARNINGS})
    add_test(NAME example_services COMMAND aios_example_services)
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
      # What takes the inventory of a Mac, for a builder elsewhere (docs/inventory.md).
      add_executable(aios_example_inventory examples/external/inventory.c)
      target_link_libraries(aios_example_inventory PRIVATE aios_host)
      target_compile_options(aios_example_inventory PRIVATE ${AIOS_WARNINGS})
      add_test(NAME example_inventory COMMAND aios_example_inventory)
      # The receipt for hardware (docs/inventory.md).
      add_executable(aios-topology tools/aios_topology.c tools/topology_observe.c)
      target_link_libraries(aios-topology PRIVATE aios_host)
      target_compile_options(aios-topology PRIVATE ${AIOS_WARNINGS})
      add_test(NAME topology_receipt COMMAND aios-topology)
      set_tests_properties(topology_receipt PROPERTIES PASS_REGULAR_EXPRESSION "RESULT=(CONSISTENT|INCONSISTENT|UNSTABLE|INCOMPLETE)")
    endif()
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    aios_add_test(host_linux aios_host)
    aios_add_test(topology aios_host tests/support/test_rig.c)
    # The Mac's part is read by this compiler against declarations of its own, and not run.
    add_library(darwin_inventory_syntax OBJECT src/platform/darwin/darwin_inventory.c)
    target_include_directories(darwin_inventory_syntax PRIVATE include)
    target_include_directories(darwin_inventory_syntax SYSTEM PRIVATE tests/mocks/darwin_stub)
    target_compile_definitions(darwin_inventory_syntax PRIVATE _GNU_SOURCE)
    target_compile_options(darwin_inventory_syntax PRIVATE ${AIOS_WARNINGS})
    # The Mac's observations likewise: Apple's branch of the source, against the same kind of declarations.
    add_library(darwin_observe_syntax OBJECT tools/topology_observe.c)
    target_include_directories(darwin_observe_syntax SYSTEM PRIVATE tests/mocks/darwin_stub)
    target_compile_definitions(darwin_observe_syntax PRIVATE __APPLE__)
    target_compile_options(darwin_observe_syntax PRIVATE ${AIOS_WARNINGS} -U__linux__)
    aios_add_test(topology_observe aios_host tools/topology_observe.c)
    aios_add_test(inventory aios_host)
    target_compile_definitions(test_inventory PRIVATE AIOS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    aios_add_test(reconcile aios_host tools/sha256.c src/service/json.c)
    target_compile_definitions(test_reconcile PRIVATE AIOS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(test_reconcile PRIVATE m)
    aios_add_test(live_contraction aios_host)
    aios_add_test(live_governance aios_host)
    set_tests_properties(live_contraction live_governance PROPERTIES RUN_SERIAL ON)
    # Managed workloads as processes. Limits need a delegated control group (docs/managed-workloads.md):
    # without AIOS_GROUP that suite is skipped, not passed.
    add_executable(workload_guest tests/fixtures/workload_guest.c)
    target_compile_options(workload_guest PRIVATE ${AIOS_WARNINGS})
    # The runtimes of the sanitizers need files, threads and address space that these programs may not have.
    # What starts and supervises them has them.
    function(aios_guest name)
      if(CMAKE_C_FLAGS MATCHES "-fsanitize=")
        target_compile_options(${name} PRIVATE -fno-sanitize=all)
        target_link_options(${name} PRIVATE -fno-sanitize=all)
      endif()
    endfunction()
    aios_guest(workload_guest)
    foreach(suite process process_cycles process_contained)
      aios_add_test(${suite} aios_host tests/support/test_rig.c tests/support/process_rig.c)
      target_compile_definitions(test_${suite} PRIVATE AIOS_GUEST="$<TARGET_FILE:workload_guest>")
      add_dependencies(test_${suite} workload_guest)
    endforeach()
    set_tests_properties(process_contained PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(without_clone3 tests/fixtures/without_clone3.c)
    target_compile_options(without_clone3 PRIVATE ${AIOS_WARNINGS})
    add_test(NAME process_without_clone3 COMMAND without_clone3 $<TARGET_FILE:test_process>)
    set_tests_properties(process_without_clone3 PROPERTIES SKIP_RETURN_CODE 77)
    # As under sudo, which allows no core file at all: a limit that is lower already must stay.
    add_test(NAME process_without_core COMMAND sh -c "ulimit -c 0 && exec \"$0\"" $<TARGET_FILE:test_process>)
    # The same for a virtual machine that has nothing else (qualification/workloads): make workload-vm.
    add_custom_target(workload_vm_programs)
    function(aios_vm_program name)
      add_executable(vm_${name} EXCLUDE_FROM_ALL ${ARGN})
      target_include_directories(vm_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
      target_link_libraries(vm_${name} PRIVATE aios_host Threads::Threads m)
      target_link_options(vm_${name} PRIVATE -static)
      target_compile_options(vm_${name} PRIVATE ${AIOS_WARNINGS})
      set_target_properties(vm_${name} PROPERTIES OUTPUT_NAME ${name} RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/vm)
      add_dependencies(workload_vm_programs vm_${name})
    endfunction()
    aios_vm_program(vm_init qualification/workloads/vm_init.c)
    aios_vm_program(workload_guest tests/fixtures/workload_guest.c)
    foreach(suite process_cycles process_contained)
      aios_vm_program(test_${suite} tests/test_${suite}.c tests/support/test_rig.c tests/support/process_rig.c)
    endforeach()
    # What the published Elpis host asks of its supervisor, checked without it. Not part of the
    # library, not installed, and nothing else needs it (docs/elpis-compatibility.md).
    option(AIOS_ELPIS_PROFILE "Build and test the compatibility profile for the published Elpis host" ON)
    if(AIOS_ELPIS_PROFILE)
      set(profile src/integration/elpis/elpis_profile.c src/integration/elpis/elpis_host.c)
      add_executable(aios-elpis-check src/integration/elpis/elpis_check.c ${profile})
      target_link_libraries(aios-elpis-check PRIVATE aios_host)
      add_executable(elpis_contract_guest tests/fixtures/elpis_contract_guest.c)
      foreach(program aios-elpis-check elpis_contract_guest)
        target_compile_options(${program} PRIVATE ${AIOS_WARNINGS})
      endforeach()
      aios_add_test(elpis_profile aios_host ${profile})
      aios_add_test(elpis_transport aios_host ${profile} tests/support/test_rig.c tests/support/process_rig.c)
      target_compile_definitions(test_elpis_transport PRIVATE AIOS_ELPIS_GUEST="$<TARGET_FILE:elpis_contract_guest>")
      add_dependencies(test_elpis_transport elpis_contract_guest)
      set_tests_properties(elpis_transport PROPERTIES SKIP_RETURN_CODE 77)
      aios_guest(elpis_contract_guest)
      aios_vm_program(elpis_contract_guest tests/fixtures/elpis_contract_guest.c)
      aios_vm_program(aios-elpis-check src/integration/elpis/elpis_check.c ${profile})
      aios_vm_program(test_elpis_transport tests/test_elpis_transport.c ${profile} tests/support/test_rig.c tests/support/process_rig.c)
    endif()
    if(AIOS_PACKAGE)
      aios_vm_program(web_engine_guest tests/fixtures/web_engine.c)
      aios_vm_program(aios-web-check qualification/sessions/web_check.c tests/support/web_rig.c ${keeper_sources})
      aios_vm_program(aios-obscura tools/sessions/obscura.c src/service/json.c)
      aios_vm_program(test_web_pages tests/test_web_pages.c tests/support/web_rig.c ${keeper_sources})
      target_compile_definitions(vm_test_web_pages PRIVATE AIOS_ENGINE="/bin/web_engine_guest")
      foreach(name aios-web-check test_web_pages)
        target_link_libraries(vm_${name} PRIVATE aios_static)
      endforeach()
    endif()
    # The measuring programs (docs/optimization). Only the soak is a test, and short here.
    foreach(program bench devices fragmentation governance placement scale soak)
      add_executable(aios_${program} benchmarks/${program}.c)
      target_link_libraries(aios_${program} PRIVATE aios_host Threads::Threads)
      target_compile_options(aios_${program} PRIVATE ${AIOS_WARNINGS})
      set_target_properties(aios_${program} PROPERTIES ENABLE_EXPORTS ON)   # bench.h looks itself up
    endforeach()
    target_link_libraries(aios_scale PRIVATE m)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      add_executable(aios_workloads benchmarks/workloads.c)
      target_link_libraries(aios_workloads PRIVATE aios_host Threads::Threads)
      target_compile_options(aios_workloads PRIVATE ${AIOS_WARNINGS})
      aios_vm_program(aios_workloads benchmarks/workloads.c)
      add_executable(aios_sessions_bench benchmarks/sessions.c)
      target_link_libraries(aios_sessions_bench PRIVATE aios_host Threads::Threads ${CMAKE_DL_LIBS})
      target_compile_options(aios_sessions_bench PRIVATE ${AIOS_WARNINGS})
      add_executable(aios_codecs benchmarks/codecs.c)
      target_link_libraries(aios_codecs PRIVATE aios_core ${CMAKE_DL_LIBS})
      target_compile_options(aios_codecs PRIVATE ${AIOS_WARNINGS})
    endif()
    add_test(NAME soak COMMAND aios_soak seconds 8 contexts 48)
    set_tests_properties(soak PROPERTIES TIMEOUT 120)
  endif()
  aios_add_test(fault_injection aios_core_faultinject tests/support/fault_alloc.c)
  # The adapters are compiled in: linking aios_posix would bring the normal core.
  foreach(suite pool_faults memory_faults device_faults)
    aios_add_test(${suite} aios_core_faultinject tests/support/test_rig.c tests/support/device_rig.c
      tests/support/fault_alloc.c src/platform/posix/platform_posix.c
      src/platform/posix/threads_posix.c src/platform/posix/memory_posix.c)
  endforeach()
  aios_add_test(session_faults aios_core_faultinject tests/support/test_rig.c tests/support/session_rig.c
    tests/support/fault_alloc.c src/platform/posix/platform_posix.c
    src/platform/posix/threads_posix.c src/platform/posix/memory_posix.c)
  aios_add_test(workload_faults aios_core_faultinject tests/support/test_rig.c tests/support/workload_rig.c
    tests/support/fault_alloc.c src/platform/posix/platform_posix.c
    src/platform/posix/threads_posix.c src/platform/posix/memory_posix.c)

  # Every public header compiles on its own as strict C11, and as C++ when a
  # C++ compiler is available.
  set(header_sources)
  foreach(header api async backend breaker client codec context control device diagnostics exchange fms host instance inventory ledger link memory physical pool process resource service session simulated topology version workload backends/cuda backends/metal backends/vulkan)
    string(REPLACE "/" "_" name ${header})
    set(source ${CMAKE_CURRENT_BINARY_DIR}/header_checks/${name}.c)
    file(WRITE ${source}.in "#include \"aios/${header}.h\"\nint aios_header_${name};\n")
    configure_file(${source}.in ${source} COPYONLY)
    list(APPEND header_sources ${source})
  endforeach()
  add_library(aios_header_check OBJECT ${header_sources})
  target_include_directories(aios_header_check PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_options(aios_header_check PRIVATE ${AIOS_WARNINGS})
  include(CheckLanguage)
  check_language(CXX)
  if(CMAKE_CXX_COMPILER)
    enable_language(CXX)
    set(source ${CMAKE_CURRENT_BINARY_DIR}/header_checks/all.cpp)
    file(WRITE ${source}.in
      "#include \"aios/api.h\"\n#include \"aios/async.h\"\n#include \"aios/context.h\"\n#include \"aios/exchange.h\"\n#include \"aios/control.h\"\n#include \"aios/device.h\"\n#include \"aios/memory.h\"\n#include \"aios/resource.h\"\n#include \"aios/fms.h\"\n#include \"aios/host.h\"\n#include \"aios/breaker.h\"\n#include \"aios/codec.h\"\n#include \"aios/physical.h\"\n#include \"aios/session.h\"\n#include \"aios/ledger.h\"\n#include \"aios/pool.h\"\n#include \"aios/process.h\"\n#include \"aios/instance.h\"\n#include \"aios/inventory.h\"\n#include \"aios/service.h\"\n#include \"aios/simulated.h\"\n#include \"aios/topology.h\"\n#include \"aios/version.h\"\n#include \"aios/workload.h\"\n#include \"aios/backends/cuda.h\"\n#include \"aios/backends/metal.h\"\n#include \"aios/backends/vulkan.h\"\nint aios_headers_cxx;\n")
    configure_file(${source}.in ${source} COPYONLY)
    add_library(aios_header_check_cxx OBJECT ${source})
    target_include_directories(aios_header_check_cxx PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(aios_header_check_cxx PRIVATE ${AIOS_WARNINGS})
  endif()

  # Instrumented builds add their own external symbols.
  set(check_symbols ON)
  if(CMAKE_C_FLAGS MATCHES "fsanitize|coverage" OR NOT CMAKE_NM)
    set(check_symbols OFF)
  endif()
  add_test(NAME portability COMMAND ${CMAKE_COMMAND}
    -DROOT=${CMAKE_CURRENT_SOURCE_DIR} -DCORE_LIB=$<TARGET_FILE:aios_core>
    -DNM=${CMAKE_NM} -DCHECK_SYMBOLS=${check_symbols} -DAPPLE_NAMES=$<BOOL:${APPLE}>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/portability_check.cmake)
  add_test(NAME failure_report COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/failure_check.cmake)

  # The symbol check itself, against recorded Mach-O listings.
  foreach(listing macho forbidden)
    add_test(NAME portability_symbols_${listing} COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR} -DCHECK_SYMBOLS=ON -DAPPLE_NAMES=1
      -DNM_OUTPUT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/symbols_${listing}.txt
      -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/portability_check.cmake)
  endforeach()
  set_tests_properties(portability_symbols_forbidden PROPERTIES
    PASS_REGULAR_EXPRESSION "core needs external symbol: pthread_create")
endif()

if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
  include(cmake/aios_backends.cmake)
endif()

# Which part a test is about: ctest -L '^devices$'. "runtime" is all that needs no device.
if(BUILD_TESTING)
  get_property(tests DIRECTORY PROPERTY TESTS)
  foreach(test IN LISTS tests)
    if(test MATCHES "(cuda|vulkan|metal)")
      set(label ${CMAKE_MATCH_1})
    elseif(test MATCHES "device|heterogeneous|backend")
      set(label devices)
    else()
      set(label runtime)
    endif()
    set_tests_properties(${test} PROPERTIES LABELS ${label})
  endforeach()
endif()
