cmake_minimum_required(VERSION 3.16)
project(AlphaPlusNfc LANGUAGES CXX)

find_package(Qt6 REQUIRED COMPONENTS DBus Gui Qml)

set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(nfcplugin MODULE nfc.cpp)
target_link_libraries(nfcplugin PRIVATE Qt6::DBus Qt6::Gui Qt6::Qml)

set(applet_dir share/plasma/plasmoids/org.alphaplus.nfc)
install(DIRECTORY applet/ DESTINATION "${applet_dir}")
install(TARGETS nfcplugin DESTINATION "${applet_dir}/contents/ui/backend")
install(DIRECTORY icons/ DESTINATION share/icons/hicolor/scalable/status)
