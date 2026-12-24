# The programs of the desktop.
target_sources(ui PRIVATE ui/calendar.cpp ui/calendar.h ui/telemetry.cpp ui/telemetry.h ui/apps.cpp)
target_link_libraries(ui PUBLIC Qt6::Network)
