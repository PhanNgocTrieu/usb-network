add_library(net_manager_core STATIC
  RouteConfigurator.cpp
  NetManagerService.cpp
)
target_include_directories(net_manager_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(net_manager_core PUBLIC auto_common)

add_executable(net-manager-daemon main.cpp)
target_link_libraries(net-manager-daemon PRIVATE net_manager_core)

install(TARGETS net-manager-daemon RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR})
