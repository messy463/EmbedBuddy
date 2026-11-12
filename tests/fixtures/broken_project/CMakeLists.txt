cmake_minimum_required(VERSION 3.20)
project(broken_project C)
set(CMAKE_C_STANDARD 11)
add_executable(broken_project
    Core/Src/main.c
)
target_include_directories(broken_project PRIVATE Core/Inc)
