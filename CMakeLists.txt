cmake_minimum_required(VERSION 3.16)
project(cryptolab LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
find_package(Boost REQUIRED)

add_executable(cryptolab kurs.cpp)
target_link_libraries(cryptolab PRIVATE Threads::Threads Boost::boost)