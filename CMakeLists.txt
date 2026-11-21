cmake_minimum_required(VERSION 3.16)
project(auto-usb-net-daemon VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(ENABLE_ASAN "Build with AddressSanitizer + UBSan (-fsanitize=address,undefined)" OFF)
option(BUILD_TESTING "Build unit tests" ON)

include(GNUInstallDirs)

# ---- System libraries ---------------------------------------------------------
set(AUTO_APT_HINT "sudo apt install -y build-essential cmake pkg-config libsystemd-dev libsdbus-c++-dev")

# libsystemd (sd-event, sd-bus, sd-daemon): via pkg-config if available,
# otherwise by searching the standard include/library paths directly.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(SYSTEMD QUIET IMPORTED_TARGET libsystemd)
endif()
if(NOT TARGET PkgConfig::SYSTEMD)
  find_path(SYSTEMD_INCLUDE_DIR systemd/sd-event.h)
  find_library(SYSTEMD_LIBRARY systemd)
  if(NOT SYSTEMD_INCLUDE_DIR OR NOT SYSTEMD_LIBRARY)
    message(FATAL_ERROR "libsystemd development files not found (package libsystemd-dev).\n"
                        "Install the build dependencies with:\n  ${AUTO_APT_HINT}")
  endif()
  add_library(PkgConfig::SYSTEMD UNKNOWN IMPORTED)
  set_target_properties(PkgConfig::SYSTEMD PROPERTIES
    IMPORTED_LOCATION "${SYSTEMD_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${SYSTEMD_INCLUDE_DIR}")
  set(SYSTEMD_VERSION "(found without pkg-config)")
endif()

find_package(sdbus-c++ QUIET)
if(NOT sdbus-c++_FOUND)
  message(FATAL_ERROR "sdbus-c++ not found (package libsdbus-c++-dev).\n"
                      "Install the build dependencies with:\n  ${AUTO_APT_HINT}")
endif()

if(sdbus-c++_VERSION VERSION_GREATER_EQUAL 2.0)
  set(AUTO_SDBUS_V2 1)
else()
  set(AUTO_SDBUS_V2 0)
endif()
message(STATUS "sdbus-c++ ${sdbus-c++_VERSION} (AUTO_SDBUS_V2=${AUTO_SDBUS_V2}), libsystemd ${SYSTEMD_VERSION}")

# ---- Common compiler flags ----------------------------------------------------
add_library(project_options INTERFACE)
target_compile_options(project_options INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
if(ENABLE_ASAN)
  target_compile_options(project_options INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer -g)
  target_link_options(project_options INTERFACE -fsanitize=address,undefined)
endif()

# ---- Internal shared library (header-only) -----------------------------------
add_library(auto_common INTERFACE)
target_include_directories(auto_common INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/common)
target_compile_definitions(auto_common INTERFACE AUTO_SDBUS_V2=${AUTO_SDBUS_V2})
target_link_libraries(auto_common INTERFACE project_options SDBusCpp::sdbus-c++ PkgConfig::SYSTEMD)

set(AUTO_CONF_DIR "/etc/auto-usb-net" CACHE PATH "Daemon configuration directory (whitelist)")

add_subdirectory(usb-manager)
add_subdirectory(net-manager)

if(BUILD_TESTING)
  enable_testing()
  add_subdirectory(tests)
endif()

# ---- API documentation (optional): cmake --build build --target doc -------------
find_package(Doxygen QUIET)
if(DOXYGEN_FOUND)
  set(DOXYGEN_PROJECT_NAME "USB & Network Daemon")
  set(DOXYGEN_EXTRACT_PRIVATE YES)
  set(DOXYGEN_EXTRACT_STATIC YES)
  set(DOXYGEN_EXTRACT_ANON_NSPACES YES)
  set(DOXYGEN_WARN_IF_UNDOCUMENTED YES)
  set(DOXYGEN_ENABLE_PREPROCESSING YES)
  set(DOXYGEN_PREDEFINED "AUTO_SDBUS_V2=1")
  set(DOXYGEN_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/docs)
  set(DOXYGEN_USE_MDFILE_AS_MAINPAGE README.md)
  set(DOXYGEN_FILE_PATTERNS "*.hpp" "*.cpp" "*.md")
  doxygen_add_docs(doc README.md docs common usb-manager net-manager tests
                   WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                   COMMENT "Generating API documentation (build/docs/html/index.html)")
endif()

# ---- Install configuration files ----------------------------------------------
install(FILES dbus-interfaces/com.automotive.NetManager.xml
        DESTINATION ${CMAKE_INSTALL_DATADIR}/dbus-1/interfaces)
install(FILES dbus-interfaces/com.automotive.NetManager.conf
        DESTINATION ${CMAKE_INSTALL_DATADIR}/dbus-1/system.d)
install(FILES config/usb-whitelist.conf DESTINATION ${AUTO_CONF_DIR})

set(SYSTEMD_UNIT_DIR "lib/systemd/system" CACHE PATH "systemd unit install directory (relative to prefix)")
configure_file(systemd/auto-usb-manager.service ${CMAKE_CURRENT_BINARY_DIR}/auto-usb-manager.service @ONLY)
configure_file(systemd/auto-net-manager.service ${CMAKE_CURRENT_BINARY_DIR}/auto-net-manager.service @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/auto-usb-manager.service
              ${CMAKE_CURRENT_BINARY_DIR}/auto-net-manager.service
        DESTINATION ${SYSTEMD_UNIT_DIR})
