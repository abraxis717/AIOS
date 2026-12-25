# Adapters for devices. Each is a library of its own: neither the runtime nor its
# tests need one, and none is linked to the interface it speaks to. What cannot be
# built or tested here is said and left out; it never fails the build.
include(GNUInstallDirs)
option(AIOS_BACKEND_CUDA "Build libaios-cuda, the adapter for NVIDIA devices" ON)

# aios_add_backend(<name> <sources...>)
function(aios_add_backend name)
  add_library(aios_${name} SHARED ${ARGN})
  set_target_properties(aios_${name} PROPERTIES OUTPUT_NAME aios-${name} EXPORT_NAME ${name}
    VERSION 1.${PROJECT_VERSION_MINOR}.${PROJECT_VERSION_PATCH} SOVERSION 1
    LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/backends/${name}/libaios-${name}.map)
  target_link_options(aios_${name} PRIVATE
    "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/backends/${name}/libaios-${name}.map")
  target_include_directories(aios_${name} PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
  target_compile_options(aios_${name} PRIVATE ${AIOS_WARNINGS})
  target_link_libraries(aios_${name} PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endfunction()

if(AIOS_BACKEND_CUDA)
  aios_add_backend(cuda src/backends/cuda/cuda.c)
  if(BUILD_TESTING)
    # An imitation of the driver, for the test alone; it is never installed.
    add_library(mock_cuda MODULE tests/mocks/mock_cuda.c)
    set_target_properties(mock_cuda PROPERTIES C_VISIBILITY_PRESET hidden)
    target_include_directories(mock_cuda PRIVATE src/backends/cuda)
    target_link_libraries(mock_cuda PRIVATE Threads::Threads)
    target_compile_options(mock_cuda PRIVATE ${AIOS_WARNINGS})
    aios_add_test(cuda aios_posix tests/support/test_rig.c tests/support/device_rig.c)
    target_link_libraries(test_cuda PRIVATE aios_cuda ${CMAKE_DL_LIBS})
    target_include_directories(test_cuda PRIVATE tests/mocks)
    target_compile_definitions(test_cuda PRIVATE MOCK_CUDA_LIBRARY="$<TARGET_FILE:mock_cuda>")
    add_dependencies(test_cuda mock_cuda)
  endif()
endif()

