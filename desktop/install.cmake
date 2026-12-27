# Where things go.
install(TARGETS ${programs} DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS aiosstyle DESTINATION ${CMAKE_INSTALL_LIBDIR}/qt6/plugins/styles)
install(TARGETS aioshttp aiosservice DESTINATION ${CMAKE_INSTALL_LIBDIR}/qt6/plugins/aios)
install(PROGRAMS session/aios-session session/aios-session-start DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY session/applications DESTINATION ${CMAKE_INSTALL_DATADIR} FILES_MATCHING PATTERN "*.desktop")
install(FILES session/aios.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/xsessions)
install(FILES assets/start-logo.png DESTINATION ${CMAKE_INSTALL_DATADIR}/aios/desktop)
foreach(name desktop metro chat)
  install(FILES ${repository}/config/defaults/${name}.json DESTINATION ${CMAKE_INSTALL_DATADIR}/aios/defaults)
  install(FILES ${repository}/config/schemas/${name}.schema.json DESTINATION ${CMAKE_INSTALL_DATADIR}/aios/schemas)
endforeach()
install(DIRECTORY ${repository}/config/presets DESTINATION ${CMAKE_INSTALL_DATADIR}/aios FILES_MATCHING PATTERN "*.json")
install(FILES session/aios-unaccelerated.conf DESTINATION ${CMAKE_INSTALL_FULL_SYSCONFDIR}/X11)
# The icons are painted, not stored.
add_custom_command(OUTPUT icons.stamp
  COMMAND aios-theme icons ${CMAKE_CURRENT_BINARY_DIR}/icons
  COMMAND ${CMAKE_COMMAND} -E touch icons.stamp DEPENDS aios-theme VERBATIM)
add_custom_target(icons ALL DEPENDS icons.stamp)
install(DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/icons/ DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor)

# Factory desktop wallpaper.
install(
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/assets/wallpapers/catato_sunshine.jpeg"
    DESTINATION share/aios/desktop/wallpapers
)
