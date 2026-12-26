# An application of its own that uses an installed runtime, and nothing else of this
# repository: no header of src/ or tests/. docs/integration-qualification.md.
cmake_minimum_required(VERSION 3.18)
project(aios_external_fixture LANGUAGES C)
find_package(AIOS 0.10 REQUIRED)
find_package(Threads REQUIRED)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_executable(external_fixture main.c host.c model.c resources.c contexts.c dependencies.c governance.c service.c measure.c devices.c soak.c)
target_compile_options(external_fixture PRIVATE -std=c11 -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(external_fixture PRIVATE AIOS::aios Threads::Threads m)
