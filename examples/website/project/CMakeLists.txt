# SPDX-License-Identifier: Apache-2.0
# --8<-- [start:project]
cmake_minimum_required(VERSION 3.25)
project(my_app LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)

include(FetchContent)
FetchContent_Declare(isoline
    GIT_REPOSITORY https://github.com/contour-terminal/isoline.git
    GIT_TAG master)
FetchContent_MakeAvailable(isoline)

add_executable(my_app main.cpp)
# isoline::text brings the engine, isoline::core, with it.
target_link_libraries(my_app PRIVATE isoline::text)
# --8<-- [end:project]
