cmake_minimum_required(VERSION 3.18)

project(mvt_server LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MVT_WARNINGS_AS_ERRORS "Treat warnings as errors" OFF)

find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)

add_library(mvt_core
  src/app/config.cpp
  src/app/records.cpp
  src/db/database.cpp
  src/db/migrations.cpp
  src/util/crypto.cpp
  src/util/csv.cpp
  src/util/html_table.cpp
  src/util/uuid.cpp
  src/util/zip.cpp
  src/util/zip_reader.cpp
  src/util/wps.cpp
  src/util/xlsx.cpp
)

target_include_directories(mvt_core
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
  SYSTEM PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)

target_link_libraries(mvt_core
  PUBLIC
    SQLite::SQLite3
    OpenSSL::Crypto
    ZLIB::ZLIB
)

target_compile_options(mvt_core PRIVATE -Wall -Wextra -Wpedantic)
if(MVT_WARNINGS_AS_ERRORS)
  target_compile_options(mvt_core PRIVATE -Werror)
endif()

add_executable(mvt_server
  src/main.cpp
)

target_link_libraries(mvt_server
  PRIVATE
    mvt_core
    Threads::Threads
)

target_compile_options(mvt_server PRIVATE -Wall -Wextra -Wpedantic)
target_compile_options(mvt_server PRIVATE -Wno-unused-parameter) # third_party/httplib.h
if(MVT_WARNINGS_AS_ERRORS)
  target_compile_options(mvt_server PRIVATE -Werror)
endif()

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
