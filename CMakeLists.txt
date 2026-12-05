cmake_minimum_required(VERSION 3.24...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for the SRT control dock" ON)
option(ENABLE_QT "Use Qt for the SRT control dock" ON)

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)

# Resolve the FFmpeg development libraries used by the standalone receiver.
if(WIN32 OR APPLE)
  # OBS's prebuilt dependency bundle is paired with this OBS source tree.
  file(GLOB OBS_FFMPEG_FINDER_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/.deps/obs-studio-*/cmake/finders")
  if(OBS_FFMPEG_FINDER_DIRS)
    list(APPEND CMAKE_MODULE_PATH ${OBS_FFMPEG_FINDER_DIRS})
  endif()
  find_package(FFmpeg 6.1 REQUIRED COMPONENTS avcodec avformat avutil swscale swresample)
  set(PLAYLINK_FFMPEG_LIBRARIES
    FFmpeg::avcodec FFmpeg::avformat FFmpeg::avutil FFmpeg::swscale FFmpeg::swresample
  )
else()
  # Ubuntu runners use the distro FFmpeg development packages via pkg-config.
  find_package(PkgConfig REQUIRED)
  foreach(component IN ITEMS avcodec avformat avutil swscale swresample)
    string(TOUPPER "${component}" component_upper)
    pkg_check_modules(PLAYLINK_${component_upper} REQUIRED IMPORTED_TARGET lib${component})
    list(APPEND PLAYLINK_FFMPEG_LIBRARIES PkgConfig::PLAYLINK_${component_upper})
  endforeach()
endif()

target_link_libraries(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    OBS::libobs
    ${PLAYLINK_FFMPEG_LIBRARIES}
)

if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_QT)
  find_package(Qt6 COMPONENTS Core Widgets REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES
      AUTOMOC ON
      AUTOUIC ON
      AUTORCC ON
  )
endif()

target_sources(${CMAKE_PROJECT_NAME} PRIVATE src/plugin-main.cpp)

set_target_properties_plugin(
  ${CMAKE_PROJECT_NAME}
  PROPERTIES
    FOLDER "plugins"
    OUTPUT_NAME ${_name}
)
