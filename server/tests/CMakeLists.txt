find_package(GTest REQUIRED)

add_executable(mvt_tests
  test_db.cpp
  test_records.cpp
  test_crypto.cpp
  test_csv.cpp
  test_html_table.cpp
  test_zip.cpp
  test_zip_reader.cpp
  test_uuid.cpp
  test_xlsx.cpp
  test_wps.cpp
)

target_link_libraries(mvt_tests
  PRIVATE
    mvt_core
    GTest::gtest_main
    Threads::Threads
)

target_compile_options(mvt_tests PRIVATE -Wall -Wextra -Wpedantic)

include(GoogleTest)
gtest_discover_tests(mvt_tests)
