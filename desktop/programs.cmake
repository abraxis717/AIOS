# The programs of the desktop.
target_sources(ui PRIVATE ui/calendar.cpp ui/calendar.h ui/telemetry.cpp ui/telemetry.h ui/compute.cpp ui/compute.h ui/grid.h ui/apps.cpp)
program(aios-shell shell/main.cpp shell/shell.cpp shell/x11.cpp shell/reporter.cpp shell/desktop.cpp shell/taskbar.cpp shell/widgets.cpp shell/tiles.cpp shell/tiles.h shell/metro.cpp)
target_link_libraries(aios-shell PRIVATE ui PkgConfig::XCB)

# Chat: the adapter needs no window, so the command line tool runs anywhere. The
# network is a module of its own, found among the plugins of Qt or next to the program.
add_library(chat STATIC chat/adapter.cpp chat/adapter.h chat/transport.h)
target_link_libraries(chat PUBLIC config)
add_library(aioshttp MODULE chat/http.cpp chat/transport.h)
target_link_libraries(aioshttp PRIVATE Qt6::Network)
# The other way to a service. The using side of the protocol is one file that needs no
# runtime; it is compiled in, so the chat works with and without one installed.
add_library(aiosservice MODULE chat/service.cpp chat/transport.h ${repository}/src/service/client.c)
target_include_directories(aiosservice PRIVATE ${repository}/include)
target_link_libraries(aiosservice PRIVATE Qt6::Core Threads::Threads)
set_target_properties(aioshttp aiosservice PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/aios)
program(aios-chat chat/main.cpp chat/window.cpp chat/window.h)
target_link_libraries(aios-chat PRIVATE ui chat)
program(aios-chatctl chat/aios-chatctl.cpp)
target_link_libraries(aios-chatctl PRIVATE chat)
program(aios-chat-mock chat/aios-chat-mock.cpp)
target_link_libraries(aios-chat-mock PRIVATE Qt6::Network)

# Applications.

program(aios-network apps/network.cpp)
target_link_libraries(aios-network PRIVATE ui)

program(aios-properties apps/properties.cpp apps/facts.cpp)
target_link_libraries(aios-properties PRIVATE ui)
program(aios-inspector apps/inspector.cpp)
target_link_libraries(aios-inspector PRIVATE ui)
program(aios-settings apps/settings.cpp apps/devices.cpp apps/facts.cpp shell/widgets.cpp)
target_link_libraries(aios-settings PRIVATE ui)

if(BUILD_TESTING)
  foreach(name grab window)
    add_executable(${name} tests/${name}.cpp)
    target_link_libraries(${name} PRIVATE Qt6::Widgets)
  endforeach()
  function(suite name)
    add_executable(test_${name} tests/test_${name}.cpp ${ARGN})
    target_link_libraries(test_${name} PRIVATE ui chat Qt6::Network Qt6::Test)
    target_compile_definitions(test_${name} PRIVATE SOURCE_PRESETS="${repository}/config/presets" SOURCE_LOGO="${CMAKE_CURRENT_SOURCE_DIR}/assets/start-logo.png")
    add_dependencies(test_${name} aioshttp aiosservice aios-chat-mock)
    add_test(NAME desktop_${name} COMMAND test_${name})
    set_tests_properties(desktop_${name} PROPERTIES TIMEOUT 120)
  endfunction()
  suite(config)
  suite(local)
  suite(relief)
  suite(logo)
  suite(chat chat/window.cpp chat/window.h)
  suite(grid shell/tiles.cpp shell/tiles.h shell/widgets.cpp)
  suite(apps apps/devices.cpp apps/facts.cpp shell/widgets.cpp)
endif()

include(install.cmake)
