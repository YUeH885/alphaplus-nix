cmake_minimum_required(VERSION 3.16)
project(AlphaPlusAutomaticBrightness LANGUAGES CXX)

find_package(Qt6 REQUIRED COMPONENTS DBus Qml Widgets)
find_package(KWin REQUIRED)

add_library(alphaplus-auto-brightness MODULE auto-brightness.cpp)
set_target_properties(alphaplus-auto-brightness PROPERTIES AUTOMOC ON PREFIX "")
target_link_libraries(alphaplus-auto-brightness PRIVATE KWin::kwin Qt6::DBus)
install(TARGETS alphaplus-auto-brightness DESTINATION "${KWIN_PLUGIN_DIR}")

add_library(alphaplusautobrightness MODULE tray-backend.cpp)
set_target_properties(alphaplusautobrightness PROPERTIES AUTOMOC ON)
target_compile_features(alphaplusautobrightness PRIVATE cxx_std_17)
target_link_libraries(alphaplusautobrightness PRIVATE Qt6::Qml Qt6::DBus)

set(applet_dir "share/plasma/plasmoids/org.alphaplus.autobrightness")
install(DIRECTORY applet/ DESTINATION "${applet_dir}")
install(TARGETS alphaplusautobrightness DESTINATION "${applet_dir}/contents/ui/backend")
install(DIRECTORY icons/ DESTINATION share/icons/hicolor/scalable/status)
