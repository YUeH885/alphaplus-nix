cmake_minimum_required(VERSION 3.16)
project(AlphaPlusAudioTuning LANGUAGES CXX)

find_package(Qt6 REQUIRED COMPONENTS Core Qml)
find_package(PkgConfig REQUIRED)
pkg_check_modules(ALSA REQUIRED IMPORTED_TARGET alsa)

set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(audiotuningplugin MODULE audio-tuning.cpp)
target_link_libraries(audiotuningplugin PRIVATE Qt6::Core Qt6::Qml PkgConfig::ALSA)

add_executable(alphaplus-audio-tuning-restore restore.cpp)
target_link_libraries(alphaplus-audio-tuning-restore PRIVATE Qt6::Core PkgConfig::ALSA)

set(applet_dir share/plasma/plasmoids/org.alphaplus.audiotuning)
install(DIRECTORY applet/ DESTINATION "${applet_dir}")
install(TARGETS audiotuningplugin DESTINATION "${applet_dir}/contents/ui/backend")
install(TARGETS alphaplus-audio-tuning-restore RUNTIME DESTINATION bin)
