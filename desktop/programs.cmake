# The programs of the desktop.
target_sources(ui PRIVATE ui/calendar.cpp ui/calendar.h ui/telemetry.cpp ui/telemetry.h ui/apps.cpp)
target_link_libraries(ui PUBLIC Qt6::Network)
program(aios-shell shell/main.cpp shell/shell.cpp shell/x11.cpp shell/desktop.cpp shell/taskbar.cpp shell/widgets.cpp shell/metro.cpp)
target_link_libraries(aios-shell PRIVATE ui PkgConfig::XCB)
set_source_files_properties(assets/start-logo.png PROPERTIES QT_RESOURCE_ALIAS start-logo.png)
qt_add_resources(aios-shell shell_files PREFIX /aios FILES assets/start-logo.png)

# Chat: the adapter needs no window, so the command line tool runs anywhere.
add_library(chat STATIC chat/adapter.cpp chat/adapter.h)
target_link_libraries(chat PUBLIC config Qt6::Network)
program(aios-chat chat/main.cpp chat/window.cpp chat/window.h)
target_link_libraries(aios-chat PRIVATE ui chat)
program(aios-chatctl chat/aios-chatctl.cpp)
target_link_libraries(aios-chatctl PRIVATE chat)
program(aios-chat-mock chat/aios-chat-mock.cpp)
target_link_libraries(aios-chat-mock PRIVATE Qt6::Network)

# Applications.
program(aios-properties apps/properties.cpp apps/facts.cpp)
target_link_libraries(aios-properties PRIVATE ui)
program(aios-settings apps/settings.cpp apps/devices.cpp apps/facts.cpp shell/widgets.cpp)
target_link_libraries(aios-settings PRIVATE ui)

if(BUILD_TESTING)
  add_executable(grab tests/grab.cpp)
  target_link_libraries(grab PRIVATE Qt6::Gui)
endif()

include(install.cmake)
