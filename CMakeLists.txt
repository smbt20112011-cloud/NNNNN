cmake_minimum_required(VERSION 3.24...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(NNNNN VERSION 0.1.0)

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI and docks" ON)
option(ENABLE_QT "Use Qt for custom UI dock" ON)

add_library(${CMAKE_PROJECT_NAME} MODULE src/plugin-main.cpp)

target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_QT)
  find_package(Qt6 COMPONENTS Widgets REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Widgets)
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES
      AUTOMOC ON
      AUTOUIC ON
      AUTORCC ON
  )
endif()

set_target_properties(
  ${CMAKE_PROJECT_NAME}
  PROPERTIES
    FOLDER "plugins"
    PREFIX ""
    OUTPUT_NAME "${CMAKE_PROJECT_NAME}"
)
