cmake_minimum_required(VERSION 4.2 FATAL_ERROR)
project(ValkronTests VERSION 0.0.1)

file(GLOB_RECURSE TEST_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp
)

add_executable(ValkronTests ${TEST_SOURCES})

target_link_libraries(ValkronTests PRIVATE Valkron gtest gtest_main)

target_include_directories(ValkronTests PRIVATE
    ${CMAKE_SOURCE_DIR}/Valkron/include
)

set_target_properties(ValkronTests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin/tests"
)

include(GoogleTest)
gtest_discover_tests(ValkronTests)
