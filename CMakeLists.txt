cmake_minimum_required(VERSION 3.21)
project(fontmix LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Test)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB fontmix_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM fontmix_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(fontmix_core STATIC ${fontmix_sources})
target_include_directories(fontmix_core PUBLIC src)
target_link_libraries(fontmix_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus)
target_compile_options(fontmix_core PUBLIC -Wall -Wextra)

add_executable(fontmix src/main.cpp src/resources.qrc)
target_link_libraries(fontmix PRIVATE fontmix_core)

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(fontmix_tests tests/fontmix_tests.cpp src/resources.qrc)
target_link_libraries(fontmix_tests PRIVATE fontmix_core Qt6::Test)
target_compile_definitions(fontmix_tests PRIVATE FONTMIX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
add_test(NAME fontmix_tests COMMAND fontmix_tests)
set_tests_properties(fontmix_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS fontmix RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/copy0401.font-mix.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/fontmix.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/fontmix)
