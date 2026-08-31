cmake_minimum_required(VERSION 3.20)
project(SHELL_IMPLEMENTATION)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra")

add_executable(SHELL_IMPLEMENTATION
        src/main.cpp
        src/shell.cpp
        src/shell.h
)