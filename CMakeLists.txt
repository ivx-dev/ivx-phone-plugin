# For an image: a build with the target's own SDK (plugins/plugin.cmake).
include(${CMAKE_SOURCE_DIR}/plugins/plugin.cmake)
# USES ivxaudio: the presenter asks ivx-audiod's node port for the call's turn, its route and its mute (step 6).
# UNITS: the process is started by its own unit, as the user ivx-phone whom D-Bus lets speak to BlueZ, oFono and obexd,
# not by Theia's supervisor; the unit and the other system files are in yocto/ (ivx-image's recipe packs them).
ivx_plugin(phone PACKAGE phone NODE Phone QML Phone.View IMPORTS ivx_plugin USES ivxaudio
           UNITS ${CMAKE_CURRENT_SOURCE_DIR}/yocto/recipes-ivx/ivx-plugin-phone/files/ivx-phone.service)

# sd-bus, the presenter's D-Bus: the SDK's libsystemd. plugin.cmake takes no further library, so it is linked here.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)
target_link_libraries(phone PRIVATE PkgConfig::SYSTEMD)
