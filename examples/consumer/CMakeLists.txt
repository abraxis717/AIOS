# A program of its own that uses the installed runtime.
cmake_minimum_required(VERSION 3.18)
project(aios_consumer LANGUAGES C)
find_package(AIOS 0.7 REQUIRED)
add_executable(consumer main.c)
target_link_libraries(consumer PRIVATE AIOS::aios)         # shared
add_executable(consumer_static main.c)
target_link_libraries(consumer_static PRIVATE AIOS::aios_static)
