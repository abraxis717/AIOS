# An application with an event loop of its own that hands work to the runtime.
cmake_minimum_required(VERSION 3.18)
project(aios_integration LANGUAGES C)
find_package(AIOS 0.8 REQUIRED)
add_executable(integration main.c)
target_link_libraries(integration PRIVATE AIOS::aios)
