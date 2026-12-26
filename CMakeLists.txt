# For an image: a build with the target's own SDK (plugins/plugin.cmake).
include(${CMAKE_SOURCE_DIR}/plugins/plugin.cmake)
ivx_plugin(phone PACKAGE phone NODE Phone QML Phone.View IMPORTS ivx_plugin)
