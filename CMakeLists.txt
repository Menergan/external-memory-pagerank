cmake_minimum_required(VERSION 3.16)
project(external_pagerank VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
find_package(OpenMP QUIET)

add_executable(external_pagerank
    src/main.cpp
    src/external_graph.cpp
    src/pagerank.cpp
)
target_include_directories(external_pagerank PRIVATE include)
target_link_libraries(external_pagerank PRIVATE Threads::Threads)
if(OpenMP_CXX_FOUND)
    target_link_libraries(external_pagerank PRIVATE OpenMP::OpenMP_CXX)
    target_compile_definitions(external_pagerank PRIVATE EP_USE_OPENMP=1)
endif()

if(MSVC)
    target_compile_options(external_pagerank PRIVATE /W4)
else()
    target_compile_options(external_pagerank PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(
        NAME external_pagerank_tests
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_pagerank.py
                $<TARGET_FILE:external_pagerank>
    )
endif()
