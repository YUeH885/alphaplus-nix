cmake_minimum_required(VERSION 3.16)
project(AlphaPlusKWinPlugin LANGUAGES CXX)

find_package(Qt6 REQUIRED COMPONENTS DBus Qml Widgets)
find_package(KF6Config REQUIRED)
find_package(KWin REQUIRED)

add_library(alphaplus-kwin-plugin MODULE
    src/autobrightness.cpp
    src/greeter_power.cpp
    src/helper_dbus.cpp
    src/keyboard.cpp
    src/lockscreen.cpp
    src/plugin.cpp
)
set_target_properties(alphaplus-kwin-plugin PROPERTIES AUTOMOC ON PREFIX "")
target_compile_features(alphaplus-kwin-plugin PRIVATE cxx_std_20)
target_link_libraries(alphaplus-kwin-plugin PRIVATE KWin::kwin KF6::ConfigCore Qt6::DBus)
install(TARGETS alphaplus-kwin-plugin DESTINATION "${KWIN_PLUGIN_DIR}")

add_library(alphaplusautobrightness MODULE src/tray-backend.cpp)
set_target_properties(alphaplusautobrightness PROPERTIES AUTOMOC ON)
target_compile_features(alphaplusautobrightness PRIVATE cxx_std_17)
target_link_libraries(alphaplusautobrightness PRIVATE Qt6::Qml Qt6::DBus)

set(applet_dir "share/plasma/plasmoids/org.alphaplus.autobrightness")
install(DIRECTORY applet/ DESTINATION "${applet_dir}")
install(TARGETS alphaplusautobrightness DESTINATION "${applet_dir}/contents/ui/backend")
install(DIRECTORY icons/ DESTINATION share/icons/hicolor/scalable/status)
