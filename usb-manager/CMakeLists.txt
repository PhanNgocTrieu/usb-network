# Core library (separated from main so unit tests can reuse it)
add_library(usb_manager_core STATIC
  UeventMonitor.cpp
  UsbPolicy.cpp
  NetManagerClient.cpp
)
target_include_directories(usb_manager_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(usb_manager_core PUBLIC auto_common)

add_executable(usb-manager-daemon main.cpp)
target_compile_definitions(usb-manager-daemon PRIVATE
  AUTO_DEFAULT_WHITELIST="${AUTO_CONF_DIR}/usb-whitelist.conf")
target_link_libraries(usb-manager-daemon PRIVATE usb_manager_core)

install(TARGETS usb-manager-daemon RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR})
