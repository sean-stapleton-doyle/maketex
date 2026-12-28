# A project that uses maketex the way another one would, through
# add_subdirectory and with an older default C++ standard. CI builds and runs
# it, so that what the maketex target fails to pass on shows up here.
cmake_minimum_required(VERSION 3.25)
project(maketex_consumer LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../.. maketex)

foreach(target maketex_cli_core maketex_app maketex_tests)
    if(TARGET ${target})
        message(FATAL_ERROR "${target} must be off by default in a subproject")
    endif()
endforeach()

add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE maketex::maketex)
