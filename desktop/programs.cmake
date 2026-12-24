# The programs of the desktop.
target_sources(ui PRIVATE ui/calendar.cpp ui/calendar.h ui/telemetry.cpp ui/telemetry.h ui/apps.cpp)
target_link_libraries(ui PUBLIC Qt6::Network)
program(aios-shell shell/main.cpp shell/shell.cpp shell/x11.cpp shell/desktop.cpp shell/taskbar.cpp shell/widgets.cpp shell/metro.cpp)
target_link_libraries(aios-shell PRIVATE ui PkgConfig::XCB)
set_source_files_properties(assets/start-logo.png PROPERTIES QT_RESOURCE_ALIAS start-logo.png)
qt_add_resources(aios-shell shell_files PREFIX /aios FILES assets/start-logo.png)

if(BUILD_TESTING)
  add_executable(grab tests/grab.cpp)
  target_link_libraries(grab PRIVATE Qt6::Gui)
endif()

