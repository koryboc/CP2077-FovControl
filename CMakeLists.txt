cmake_minimum_required(VERSION 3.25)

project(FovControl VERSION 2.51.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS OFF)
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)

# SYSTEM keeps warnings from the SDK headers out of the build output. Our own code still gets all of them.
add_subdirectory(deps/red4ext.sdk SYSTEM)

add_library(FovControl SHARED src/red4ext/main.cpp)

if(WIN32)
  target_sources(FovControl PRIVATE ${CMAKE_SOURCE_DIR}/src/red4ext/version.rc)

  # Only version.rc gets the build time. As a target-wide define it would change every minute
  # and force main.cpp to recompile on every build.
  string(TIMESTAMP FOVCONTROL_BUILD_YEAR "%Y")
  string(TIMESTAMP FOVCONTROL_BUILD_STAMP "%Y%m%d%H%M")
  set_source_files_properties(${CMAKE_SOURCE_DIR}/src/red4ext/version.rc PROPERTIES COMPILE_DEFINITIONS
    "FOVCONTROL_BUILD_YEAR_STR=\"${FOVCONTROL_BUILD_YEAR}\";FOVCONTROL_BUILD_STAMP_STR=\"${FOVCONTROL_BUILD_STAMP}\"")
endif()

target_link_libraries(FovControl PRIVATE RED4ext.SDK)

get_target_property(SDK_TYPE RED4ext.SDK TYPE)

# The SDK sources compile with hundreds of warnings that are not ours to fix.
if(NOT SDK_TYPE STREQUAL "INTERFACE_LIBRARY")
  target_compile_options(RED4ext.SDK PRIVATE /w)
endif()

# build.sh fills this with symlinks for SDK includes whose case does not match the files on disk.
set(SDK_CASE_FIX_DIR ${CMAKE_BINARY_DIR}/sdk-case-fix)
if(EXISTS ${SDK_CASE_FIX_DIR})
  if(SDK_TYPE STREQUAL "INTERFACE_LIBRARY")
    target_include_directories(RED4ext.SDK SYSTEM INTERFACE ${SDK_CASE_FIX_DIR})
  else()
    target_include_directories(RED4ext.SDK SYSTEM PUBLIC ${SDK_CASE_FIX_DIR})
  endif()
endif()

# The version above is the only place to change it. main.cpp and version.rc read these.
target_compile_definitions(FovControl PRIVATE
  FOVCONTROL_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
  FOVCONTROL_VERSION_MINOR=${PROJECT_VERSION_MINOR}
  FOVCONTROL_VERSION_PATCH=${PROJECT_VERSION_PATCH}
  FOVCONTROL_VERSION_STR="${PROJECT_VERSION}"
)

if(EXISTS ${CMAKE_SOURCE_DIR}/vendor/RedLib/CMakeLists.txt)
  add_subdirectory(vendor/RedLib)
  target_link_libraries(FovControl PRIVATE RedLib)
endif()

set_target_properties(FovControl PROPERTIES OUTPUT_NAME FovControl)

set_target_properties(FovControl PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/bin/red4ext/plugins/FovControl)

add_custom_command(
  TARGET FovControl
  POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E remove_directory
    "${CMAKE_SOURCE_DIR}/bin/r6"
  COMMAND ${CMAKE_COMMAND} -E make_directory
    "${CMAKE_SOURCE_DIR}/bin/r6/scripts/FovControl"
  COMMAND ${CMAKE_COMMAND} -E copy
    "${CMAKE_SOURCE_DIR}/src/redscript/FovControl.reds"
    "${CMAKE_SOURCE_DIR}/bin/r6/scripts/FovControl/FovControl.reds"
)
