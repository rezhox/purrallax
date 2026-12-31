cmake_minimum_required(VERSION 3.16)
project(purrallax_bridge LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Quick Qml)
find_package(OpenGL REQUIRED)

add_library(purrallaxbridge MODULE
    purrallax_bridge_plugin.cpp
)

target_link_libraries(purrallaxbridge PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Quick
    Qt6::Qml
    EGL
    OpenGL::GL
)

set_target_properties(purrallaxbridge PROPERTIES
    OUTPUT_NAME "purrallaxbridge"
    PREFIX "lib"
)
