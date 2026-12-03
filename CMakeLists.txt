cmake_minimum_required(VERSION 3.24...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(NNNNN VERSION 0.1.0)

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI and docks" ON)
option(ENABLE_QT "Use Qt for custom UI dock" ON)

include(obs-plugintemplate)

if(ENABLE_QT)
  find_package(Qt6 COMPONENTS Widgets REQUIRED)
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES
      AUTOMOC ON
      AUTOUIC ON
      AUTORCC ON
  )
endif()

target_sources(${CMAKE_PROJECT_NAME} PRIVATE src/plugin-main.c)

target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

if(ENABLE_FRONTEND_API)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_QT)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Widgets)
endif()

set_target_properties_passed(
  ${CMAKE_PROJECT_NAME}
  PROPERTIES
    FOLDER "plugins"
    PREFIX ""
    OUTPUT_NAME "${CMAKE_PROJECT_NAME}"
)

setup_plugin_target(${CMAKE_PROJECT_NAME})
