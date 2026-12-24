# Host unit tests for libhubproto.
add_executable(hubproto_tests
  test_main.cpp
  test_smoke.cpp
  test_crc16.cpp
  test_cobs.cpp
  test_header.cpp
  test_payload_declare.cpp
  test_payload_state.cpp
  test_payload_ota.cpp
  test_payload_matter.cpp
  test_matter_routing.cpp
  test_payload_thread_dataset.cpp
  test_payload_identify.cpp
  test_payload_chip_self.cpp
  test_payload_chip_meta.cpp
  test_payload_bind.cpp
  test_units.cpp
  test_frame.cpp)

target_link_libraries(hubproto_tests PRIVATE hubproto doctest::doctest keystone_warnings)

doctest_discover_tests(hubproto_tests)
