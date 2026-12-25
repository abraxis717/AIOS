# Four small applications that use an installed runtime; docs/external-integration.md.
cmake_minimum_required(VERSION 3.18)
project(aios_external_examples LANGUAGES C)
find_package(AIOS 0.9 REQUIRED)
foreach(name graph revocation service client)
  add_executable(${name} ${name}.c)
  target_link_libraries(${name} PRIVATE AIOS::aios)
endforeach()
