add_executable(unit_tests test_main.cpp)
target_link_libraries(unit_tests PRIVATE usb_manager_core net_manager_core)
add_test(NAME unit_tests COMMAND unit_tests)
