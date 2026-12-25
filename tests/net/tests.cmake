aether_test(net_tests net/tcp_test.cpp)
target_link_libraries(net_tests PRIVATE aether_net aether_platform)
set_tests_properties(net_tests PROPERTIES TIMEOUT 120)
