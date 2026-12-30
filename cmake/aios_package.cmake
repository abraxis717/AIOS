# The runtime as one library for other programs: libaios.so.<ABI> and libaios.a,
# headers, CMake and pkg-config metadata, aiosctl. Linux only; the libraries built
# by CMakeLists.txt itself stay what other platforms use.
include(GNUInstallDirs)
set(AIOS_ABI 1)   # AIOS_ABI_VERSION in include/aios/api.h
set(AIOS_ALL_SOURCES ${AIOS_CORE_SOURCES}
  src/platform/posix/platform_posix.c src/platform/posix/threads_posix.c src/platform/posix/memory_posix.c
  src/platform/common/host_math.c src/platform/common/host_source.c src/platform/common/topology.c
  src/platform/common/inventory.c src/platform/common/inventory_gpu.c src/platform/common/inventory_graphics.c src/platform/common/inventory_text.c src/platform/darwin/darwin_graph.c
  src/platform/linux/linux_parse.c src/platform/linux/linux_host.c src/platform/linux/linux_notify.c src/platform/linux/linux_topology.c src/platform/linux/linux_process.c src/platform/linux/linux_physical.c
  src/platform/linux/linux_inventory.c src/platform/linux/linux_graphics.c src/platform/linux/linux_drm.c
  src/service/version.c src/service/json.c src/service/profile.c src/service/diagnostics.c src/service/backend_library.c src/service/instance.c
  src/service/service.c src/service/client.c)

add_library(aios_shared SHARED ${AIOS_ALL_SOURCES})
add_library(aios_static STATIC ${AIOS_ALL_SOURCES})
foreach(target aios_shared aios_static)
  set_target_properties(${target} PROPERTIES OUTPUT_NAME aios)
  target_include_directories(${target} PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
  target_compile_options(${target} PRIVATE ${AIOS_WARNINGS})
endforeach()
set_target_properties(aios_shared PROPERTIES EXPORT_NAME aios VERSION ${AIOS_ABI}.${PROJECT_VERSION_MINOR}.${PROJECT_VERSION_PATCH}
  SOVERSION ${AIOS_ABI} LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/abi/libaios.map)
target_link_options(aios_shared PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/abi/libaios.map")
target_link_libraries(aios_shared PRIVATE Threads::Threads m ${CMAKE_DL_LIBS})
target_link_libraries(aios_static PUBLIC Threads::Threads m ${CMAKE_DL_LIBS})

add_executable(aiosctl tools/aiosctl.c tools/aiosctl_inventory.c tools/aiosctl_reconcile.c tools/aiosctl_sessions.c tools/sha256.c src/service/json.c)
target_link_libraries(aiosctl PRIVATE aios_shared m)
target_compile_options(aiosctl PRIVATE ${AIOS_WARNINGS})
target_compile_definitions(aiosctl PRIVATE AIOS_DATADIR="${CMAKE_INSTALL_FULL_DATADIR}/aios"
  AIOS_SYSCONFDIR="${CMAKE_INSTALL_FULL_SYSCONFDIR}/aios")

# The session keeper, and what lets an Obscura worker serve it (docs/browser-sessions.md). The
# worker itself is a program of somebody else and not built here.
set(AIOS_LIBEXEC ${CMAKE_INSTALL_FULL_LIBDIR}/aios)
set(keeper_sources tools/sessions/engine.c tools/sessions/page.c tools/sessions/policy.c tools/sessions/programs.c
  tools/sessions/text.c tools/sessions/volatile.c tools/sessions/web.c)
add_executable(aios-sessions tools/sessions/keeper.c ${keeper_sources})
target_link_libraries(aios-sessions PRIVATE aios_shared Threads::Threads)
target_compile_definitions(aios-sessions PRIVATE AIOS_WEB_ENGINE="${AIOS_LIBEXEC}/aios-obscura")
add_executable(aios-obscura tools/sessions/obscura.c src/service/json.c)
target_compile_definitions(aios-obscura PRIVATE AIOS_OBSCURA_WORKER="${AIOS_LIBEXEC}/obscura-worker")
target_link_libraries(aios-obscura PRIVATE m)
foreach(target aios-sessions aios-obscura)
  target_compile_options(${target} PRIVATE ${AIOS_WARNINGS})
endforeach()

include(CMakePackageConfigHelpers)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/AIOSConfigVersion.cmake COMPATIBILITY SameMajorVersion)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/AIOSConfig.cmake
  "include(CMakeFindDependencyMacro)\nfind_dependency(Threads)\ninclude(\"\${CMAKE_CURRENT_LIST_DIR}/AIOSTargets.cmake\")\n# Adapters that are installed: AIOS::cuda, AIOS::vulkan.\nforeach(adapter cuda vulkan)\n  include(\"\${CMAKE_CURRENT_LIST_DIR}/AIOS-\${adapter}Targets.cmake\" OPTIONAL)\nendforeach()\n")
set(AIOS_DL "")
foreach(library IN LISTS CMAKE_DL_LIBS)
  string(APPEND AIOS_DL "-l${library}")
endforeach()
configure_file(cmake/aios.pc.in ${CMAKE_CURRENT_BINARY_DIR}/aios.pc @ONLY)
set(package_dir ${CMAKE_INSTALL_LIBDIR}/cmake/AIOS)
install(TARGETS aios_shared EXPORT AIOSTargets LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  COMPONENT runtime NAMELINK_COMPONENT devel)
install(TARGETS aios_static EXPORT AIOSTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT devel)
install(EXPORT AIOSTargets NAMESPACE AIOS:: DESTINATION ${package_dir} COMPONENT devel)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/AIOSConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/AIOSConfigVersion.cmake
  DESTINATION ${package_dir} COMPONENT devel)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/aios.pc DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig COMPONENT devel)
install(DIRECTORY include/aios DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} COMPONENT devel FILES_MATCHING PATTERN "*.h")
install(TARGETS aiosctl aios-sessions DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT tools)
install(TARGETS aios-obscura DESTINATION ${CMAKE_INSTALL_LIBDIR}/aios COMPONENT obscura)
# The receipt of what a computer is made of (docs/inventory.md).
add_executable(aios_topology_receipt tools/aios_topology.c tools/topology_observe.c)
target_link_libraries(aios_topology_receipt PRIVATE aios_shared)
target_compile_options(aios_topology_receipt PRIVATE ${AIOS_WARNINGS})
set_target_properties(aios_topology_receipt PROPERTIES OUTPUT_NAME aios-topology)
install(TARGETS aios_topology_receipt DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT tools)
# The soak, for aios-qualify.
add_executable(aios_soak_installed benchmarks/soak.c)
target_link_libraries(aios_soak_installed PRIVATE aios_shared Threads::Threads)
target_compile_options(aios_soak_installed PRIVATE ${AIOS_WARNINGS})
set_target_properties(aios_soak_installed PROPERTIES OUTPUT_NAME aios-soak)
install(TARGETS aios_soak_installed DESTINATION lib/aios COMPONENT tools)
install(PROGRAMS tools/aios-run tools/aios-usb-write tools/aios-persist tools/aios-qualify DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT tools)
install(DIRECTORY config/profiles DESTINATION ${CMAKE_INSTALL_DATADIR}/aios COMPONENT tools FILES_MATCHING PATTERN "*.json")
install(FILES config/schemas/runtime.schema.json DESTINATION ${CMAKE_INSTALL_DATADIR}/aios/schemas COMPONENT tools)

if(BUILD_TESTING)
  add_executable(aios_profiles benchmarks/profiles.c)
  target_link_libraries(aios_profiles PRIVATE aios_shared Threads::Threads)
  target_compile_options(aios_profiles PRIVATE ${AIOS_WARNINGS})
  add_executable(test_service tests/test_service.c src/service/json.c)
  target_include_directories(test_service PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests ${CMAKE_CURRENT_SOURCE_DIR}/src/service)
  target_link_libraries(test_service PRIVATE aios_shared Threads::Threads)
  target_compile_options(test_service PRIVATE ${AIOS_WARNINGS})
  target_compile_definitions(test_service PRIVATE AIOS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  add_test(NAME service COMMAND test_service)
  add_executable(test_physical tests/test_physical.c)
  target_include_directories(test_physical PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(test_physical PRIVATE aios_shared Threads::Threads)
  target_compile_options(test_physical PRIVATE ${AIOS_WARNINGS})
  add_test(NAME physical COMMAND test_physical)
  # The session keeper with a browser engine that does what its address says.
  add_executable(web_engine tests/fixtures/web_engine.c)
  target_compile_options(web_engine PRIVATE ${AIOS_WARNINGS})
  if(CMAKE_C_FLAGS MATCHES "-fsanitize=")      # their runtimes need more than this program may have
    target_compile_options(web_engine PRIVATE -fno-sanitize=all)
    target_link_options(web_engine PRIVATE -fno-sanitize=all)
  endif()
  add_executable(test_web_pages tests/test_web_pages.c tests/support/web_rig.c ${keeper_sources})
  target_include_directories(test_web_pages PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(test_web_pages PRIVATE aios_shared Threads::Threads)
  target_compile_options(test_web_pages PRIVATE ${AIOS_WARNINGS})
  target_compile_definitions(test_web_pages PRIVATE AIOS_ENGINE="$<TARGET_FILE:web_engine>")
  add_dependencies(test_web_pages web_engine)
  add_test(NAME web_pages COMMAND test_web_pages)
  add_executable(test_programs tests/test_programs.c ${keeper_sources})
  target_include_directories(test_programs PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(test_programs PRIVATE aios_shared Threads::Threads)
  target_compile_options(test_programs PRIVATE ${AIOS_WARNINGS})
  add_test(NAME programs COMMAND test_programs)
  # With a real one: aios-web-check ENGINE WORKER (docs/browser-sessions.md).
  add_executable(aios-web-check qualification/sessions/web_check.c tests/support/web_rig.c ${keeper_sources})
  target_include_directories(aios-web-check PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(aios-web-check PRIVATE aios_static)
  target_compile_options(aios-web-check PRIVATE ${AIOS_WARNINGS})
  set_tests_properties(web_pages PROPERTIES TIMEOUT 300 RUN_SERIAL ON)
  add_executable(test_local_service tests/test_local_service.c tests/support/test_rig.c tests/support/test_platform.c)
  target_include_directories(test_local_service PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests ${CMAKE_CURRENT_SOURCE_DIR}/src/service)
  target_link_libraries(test_local_service PRIVATE aios_shared Threads::Threads)
  target_compile_options(test_local_service PRIVATE ${AIOS_WARNINGS})
  add_test(NAME local_service COMMAND test_local_service)
  set_tests_properties(service local_service PROPERTIES TIMEOUT 300)
  add_test(NAME abi_exports COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
    -DLIB=$<TARGET_FILE:aios_shared> -DNM=${CMAKE_NM} -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/abi_exports.cmake)
  add_executable(aios_devices_served tests/support/devices_served.c)
  target_link_libraries(aios_devices_served PRIVATE aios_shared)
  target_compile_options(aios_devices_served PRIVATE ${AIOS_WARNINGS})
  add_test(NAME aiosctl COMMAND ${CMAKE_COMMAND} -DCTL=$<TARGET_FILE:aiosctl> -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
    -DDEVICES=$<TARGET_FILE:aios_devices_served> -DWORK=${CMAKE_CURRENT_BINARY_DIR}/aiosctl_test -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/aiosctl_check.cmake)
  # The integration examples and the Python binding, as programs of their own.
  foreach(example integration/main external/graph external/revocation external/service external/client external/devices external/inventory)
    string(REGEX REPLACE "/main$|external/" "" name ${example})
    add_executable(aios_example_${name} examples/${example}.c)
    target_link_libraries(aios_example_${name} PRIVATE aios_shared)
    target_compile_options(aios_example_${name} PRIVATE ${AIOS_WARNINGS})
  endforeach()
  add_test(NAME example_integration COMMAND aios_example_integration $<TARGET_FILE:aios_shared>)
  add_test(NAME example_graph COMMAND aios_example_graph)
  add_test(NAME example_revocation COMMAND aios_example_revocation)
  add_test(NAME example_inventory COMMAND aios_example_inventory)
  set_tests_properties(example_inventory PROPERTIES PASS_REGULAR_EXPRESSION "can be given a thread by affinity.*Graphics processors: [0-9]+.*Accelerators: [0-9]+")
  add_library(aios_spare MODULE examples/external/adapter.c)
  target_include_directories(aios_spare PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(aios_spare PRIVATE Threads::Threads)
  target_compile_options(aios_spare PRIVATE ${AIOS_WARNINGS})
  add_test(NAME example_devices COMMAND aios_example_devices $<TARGET_FILE:aios_spare>)
  set_tests_properties(example_devices PROPERTIES PASS_REGULAR_EXPRESSION "there and back: the same.*1 device besides" FAIL_REGULAR_EXPRESSION "NOT the same;status")
  add_test(NAME example_no_devices COMMAND aios_example_devices none-such)
  set_tests_properties(example_no_devices PROPERTIES PASS_REGULAR_EXPRESSION "without: none-such.*0 devices besides")
  add_test(NAME example_local_service COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/example_service.sh
    $<TARGET_FILE:aios_example_service> $<TARGET_FILE:aios_example_client> $<TARGET_FILE:aiosctl>)
  set_tests_properties(example_local_service PROPERTIES TIMEOUT 300)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(aios_example_supervise examples/external/supervise.c)
    target_link_libraries(aios_example_supervise PRIVATE aios_shared)
    target_compile_options(aios_example_supervise PRIVATE ${AIOS_WARNINGS})
    add_test(NAME example_supervise COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/example_supervise.sh
      $<TARGET_FILE:aios_example_supervise> $<TARGET_FILE:workload_guest> $<TARGET_FILE:aiosctl>)
  endif()
  # The external fixture: here against the library just built, by itself against an
  # installed one (qualification/external/CMakeLists.txt).
  set(AIOS_FIXTURE qualification/external)
  add_executable(external_fixture ${AIOS_FIXTURE}/main.c ${AIOS_FIXTURE}/host.c ${AIOS_FIXTURE}/model.c
    ${AIOS_FIXTURE}/resources.c ${AIOS_FIXTURE}/contexts.c ${AIOS_FIXTURE}/dependencies.c
    ${AIOS_FIXTURE}/governance.c ${AIOS_FIXTURE}/service.c ${AIOS_FIXTURE}/measure.c ${AIOS_FIXTURE}/devices.c ${AIOS_FIXTURE}/soak.c)
  target_link_libraries(external_fixture PRIVATE aios_shared Threads::Threads m)
  target_compile_options(external_fixture PRIVATE ${AIOS_WARNINGS})
  foreach(stage resources contexts dependencies governance service matrix devices device_matrix)
    add_test(NAME external_${stage} COMMAND external_fixture ${stage})
    set_tests_properties(external_${stage} PROPERTIES TIMEOUT 300)
  endforeach()
  find_package(Python3 3.9 COMPONENTS Interpreter)
  if(Python3_FOUND)
    add_library(aios_python_native MODULE tests/python_native.c)
    target_include_directories(aios_python_native PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(aios_python_native PRIVATE ${AIOS_WARNINGS})
    add_test(NAME keeper COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/keeper_check.py
      $<TARGET_FILE:aios-sessions> $<TARGET_FILE:aiosctl> $<TARGET_FILE:web_engine>)
    set_tests_properties(keeper PROPERTIES TIMEOUT 300)
    add_test(NAME python COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_python.py
      $<TARGET_FILE:aios_shared> $<TARGET_FILE:aios_python_native> $<TARGET_FILE:aios_spare>)
    # The planner with the collector just built: from a machine to a plan, and back at its start.
    add_test(NAME target_plan COMMAND ${Python3_EXECUTABLE} -B -m unittest test_target_plan)
    set_tests_properties(target_plan PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/distribution/deployment
      ENVIRONMENT "AIOS_COLLECTOR=$<TARGET_FILE:aiosctl>" FAIL_REGULAR_EXPRESSION "skipped")
    add_test(NAME topology_receipt COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/topology_receipt_check.py $<TARGET_FILE:aios_topology_receipt>)
    # An instrumented library needs its runtime in the interpreter first, and the
    # interpreter itself keeps memory until it ends.
    if(CMAKE_C_FLAGS MATCHES "fsanitize=(address|thread)")
      if(CMAKE_MATCH_1 STREQUAL "address")
        set(preload asan)
      else()
        set(preload tsan)
      endif()
      # Clang has its own under a name of its own; it answers with GCC's as well, which
      # lacks what Clang calls. A name without a directory means that there is none.
      foreach(name clang_rt.${preload}-${CMAKE_SYSTEM_PROCESSOR} clang_rt.${preload} ${preload})
        execute_process(COMMAND ${CMAKE_C_COMPILER} -print-file-name=lib${name}.so
          OUTPUT_VARIABLE runtime OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(IS_ABSOLUTE "${runtime}")
          break()
        endif()
      endforeach()
      set_tests_properties(python PROPERTIES ENVIRONMENT "LD_PRELOAD=${runtime};ASAN_OPTIONS=detect_leaks=0")
    endif()
  endif()
  add_test(NAME tools COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools_check.sh ${CMAKE_CURRENT_BINARY_DIR}/tools_test)
endif()
