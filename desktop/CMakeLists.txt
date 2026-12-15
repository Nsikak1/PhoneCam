cmake_minimum_required(VERSION 3.16)
project(phonecamd LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libswscale libavutil)
find_package(Threads REQUIRED)
pkg_check_modules(PULSE IMPORTED_TARGET libpulse-simple)

add_executable(phonecamd src/main.cpp)
target_compile_options(phonecamd PRIVATE -Wall -Wextra)
target_link_libraries(phonecamd PRIVATE PkgConfig::FFMPEG Threads::Threads)
if(PULSE_FOUND)
  target_compile_definitions(phonecamd PRIVATE HAVE_PULSE)
  target_link_libraries(phonecamd PRIVATE PkgConfig::PULSE)
else()
  message(WARNING "libpulse-simple not found: phone microphone support disabled (apt install libpulse-dev)")
endif()

install(TARGETS phonecamd RUNTIME DESTINATION bin)

add_executable(convtest tests/convtest.cpp)
target_link_libraries(convtest PRIVATE PkgConfig::FFMPEG)
