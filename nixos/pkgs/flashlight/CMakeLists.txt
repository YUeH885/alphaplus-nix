cmake_minimum_required(VERSION 3.16)
project(AlphaPlusFlashlight LANGUAGES CXX)

find_package(Qt6 REQUIRED COMPONENTS Qml)

set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(flashlightplugin MODULE flashlight.cpp)
target_link_libraries(flashlightplugin PRIVATE Qt6::Qml)

set(applet_dir share/plasma/plasmoids/org.alphaplus.flashlight)
install(DIRECTORY applet/ DESTINATION "${applet_dir}")
install(TARGETS flashlightplugin DESTINATION "${applet_dir}/contents/ui/backend")
