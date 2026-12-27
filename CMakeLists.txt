# For an image: a build with the target's own SDK, against a checkout of ivx-hmi (-DIVX_HMI=..., as ivx-image's recipe
# gives it). A plugin in its own repository sets up the whole project: ivx-hmi's top file is not there.
cmake_minimum_required(VERSION 3.25)
project(ivx_plugin_phone LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_SKIP_RPATH ON)
if(NOT IVX_HMI)
    message(FATAL_ERROR "IVX_HMI: ivx-hmi's folder, for plugins/plugin.cmake (-DIVX_HMI=...)")
endif()
find_package(TheiaNode CONFIG REQUIRED)
find_package(Qt6 6.12 REQUIRED COMPONENTS Core)
find_package(PkgConfig REQUIRED)
include(GNUInstallDirs)
add_subdirectory(${IVX_HMI}/plugins/common ${CMAKE_BINARY_DIR}/plugins_common)
# ivxaudio_pb, the messages of ivx-audiod's node port (USES ivxaudio); the audio service's own node stays out of the build
add_subdirectory(${IVX_HMI}/audiod/node ${CMAKE_BINARY_DIR}/audiod_node EXCLUDE_FROM_ALL)
include(${IVX_HMI}/plugins/plugin.cmake)

# USES ivxaudio: the presenter asks ivx-audiod's node port for the call's turn, its route and its mute (step 6).
# UNITS: the process is started by its own unit, as the user ivx-phone whom D-Bus lets speak to BlueZ, oFono and obexd,
# not by Theia's supervisor; the other system files in yocto/ are installed by ivx-image's recipe, not here.
ivx_plugin(phone PACKAGE phone NODE Phone QML Phone.View IMPORTS ivx_plugin USES ivxaudio
           UNITS ${CMAKE_CURRENT_SOURCE_DIR}/yocto/recipes-ivx/ivx-plugin-phone/files/ivx-phone.service)

# sd-bus, the presenter's D-Bus: the SDK's libsystemd. plugin.cmake takes no further library, so it is linked here.
pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)
target_link_libraries(phone PRIVATE PkgConfig::SYSTEMD)

# Whether the car is parked, of Theia's State Management: ivx-hmi's vehicle/state, which has no CMake file of its own (IVI Core compiles it too).
set(sm system/services/sm/sm)
theia_nanopb(${IVX_HMI}/vehicle/proto ${sm} ${CMAKE_CURRENT_BINARY_DIR})
add_library(car_watch STATIC ${IVX_HMI}/vehicle/state/CarWatch.cc ${sm}.pb.c)
target_include_directories(car_watch PUBLIC ${IVX_HMI}/vehicle/state ${IVX_HMI}/ivi-core PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(car_watch PUBLIC theia::runtime)
target_link_libraries(phone PRIVATE car_watch)
