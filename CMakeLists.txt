cmake_minimum_required(VERSION 3.16)
project(lab5 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)

add_library(sqlite3 STATIC third_party/sqlite/sqlite3.c)
target_include_directories(sqlite3 PUBLIC third_party/sqlite)

add_executable(logger
  main.cpp
  serial.cpp
  database.cpp
  http.cpp
)
target_link_libraries(logger PRIVATE sqlite3 Threads::Threads ${CMAKE_DL_LIBS})

if(WIN32)
  target_link_libraries(logger PRIVATE ws2_32)
endif()

if(MSVC)
  target_compile_options(logger PRIVATE /utf-8)
endif()

add_executable(simulator simulator.cpp serial.cpp)
if(WIN32)
  # nothing extra
endif()
