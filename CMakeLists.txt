cmake_minimum_required(VERSION 3.24...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(NNNNN VERSION 0.1.0)

target_sources(${CMAKE_PROJECT_NAME} PRIVATE src/plugin-main.cpp)

set_target_properties(
  ${CMAKE_PROJECT_NAME}
  PROPERTIES
    FOLDER "plugins"
    PREFIX ""
    OUTPUT_NAME "${CMAKE_PROJECT_NAME}"
)

setup_plugin_target(${CMAKE_PROJECT_NAME})
