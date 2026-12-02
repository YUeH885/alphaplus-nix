cmake_minimum_required(VERSION 3.16)
project(AlphaPlusChargeControl LANGUAGES CXX)

find_package(Qt6 REQUIRED COMPONENTS Core DBus Qml)
find_package(KF6Auth REQUIRED)
find_package(KF6CoreAddons REQUIRED)

set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(alphaplus-charge-control charge-control.cpp)
target_link_libraries(alphaplus-charge-control PRIVATE Qt6::Core Qt6::DBus KF6::AuthCore)
install(TARGETS alphaplus-charge-control DESTINATION libexec)

add_library(bypasschargingplugin MODULE bypass-charging.cpp)
target_link_libraries(bypasschargingplugin PRIVATE Qt6::DBus Qt6::Qml KF6::AuthCore KF6::CoreAddons)

set(applet_dir share/plasma/plasmoids/org.alphaplus.bypasscharging)
install(DIRECTORY applet/ DESTINATION "${applet_dir}")
install(TARGETS bypasschargingplugin DESTINATION "${applet_dir}/contents/ui/backend")
install(DIRECTORY icons/ DESTINATION share/icons/hicolor/scalable/status)

set(activation org.kde.powerdevil.chargethresholdhelper.service)
configure_file("${activation}.in" "${activation}" @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/${activation}" DESTINATION share/dbus-1/system-services)
install(FILES org.alphaplus.chargecontrol.policy DESTINATION share/polkit-1/actions)
