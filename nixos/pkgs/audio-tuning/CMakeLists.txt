cmake_minimum_required(VERSION 3.16)
project(AlphaPlusAudioTuning LANGUAGES CXX)

find_package(Qt6 REQUIRED COMPONENTS Core Qml)
find_package(PkgConfig REQUIRED)
pkg_check_modules(ALSA REQUIRED IMPORTED_TARGET alsa)
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)

set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(audiotuningplugin MODULE audio-tuning.cpp)
target_link_libraries(audiotuningplugin PRIVATE Qt6::Core Qt6::Qml PkgConfig::ALSA)

add_executable(alphaplus-audio-tuningd daemon.cpp)
target_link_libraries(alphaplus-audio-tuningd PRIVATE Qt6::Core PkgConfig::ALSA PkgConfig::PIPEWIRE)

set(applet_dir share/plasma/plasmoids/org.alphaplus.audiotuning)
install(DIRECTORY applet/ DESTINATION "${applet_dir}")
install(TARGETS audiotuningplugin DESTINATION "${applet_dir}/contents/ui/backend")
install(TARGETS alphaplus-audio-tuningd RUNTIME DESTINATION bin)
