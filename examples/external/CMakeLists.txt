# Small applications that use an installed runtime (docs/external-integration.md), and an
# adapter for a device (docs/device-adapters.md).
cmake_minimum_required(VERSION 3.18)
project(aios_external_examples LANGUAGES C)
find_package(AIOS 0.10 REQUIRED)
find_package(Threads REQUIRED)
set(names graph revocation service client devices inventory)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  list(APPEND names supervise)         # processes under supervision: aios/process.h
endif()
foreach(name ${names})
  add_executable(${name} ${name}.c)
  target_link_libraries(${name} PRIVATE AIOS::aios)
endforeach()
# It needs the headers of the runtime and not its library.
add_library(aios-spare MODULE adapter.c)
target_include_directories(aios-spare PRIVATE $<TARGET_PROPERTY:AIOS::aios,INTERFACE_INCLUDE_DIRECTORIES>)
target_link_libraries(aios-spare PRIVATE Threads::Threads)
