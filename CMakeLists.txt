cmake_minimum_required(VERSION 3.15)
project(llama-cpp-tools VERSION 0.2.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(LCT_RELEASE_TAG "" CACHE STRING "Expected release tag (empty for development builds)")
if(LCT_RELEASE_TAG AND NOT LCT_RELEASE_TAG STREQUAL "v${PROJECT_VERSION}")
  message(FATAL_ERROR "Release tag '${LCT_RELEASE_TAG}' must equal v${PROJECT_VERSION}")
endif()

find_package(nlohmann_json 3.11 CONFIG REQUIRED)
find_package(Threads REQUIRED)

add_library(llama_cpp_tools SHARED src/tool_registry.cpp)
add_library(llama_cpp_tools::llama_cpp_tools ALIAS llama_cpp_tools)
target_compile_features(llama_cpp_tools PUBLIC cxx_std_17)
target_link_libraries(llama_cpp_tools PUBLIC nlohmann_json::nlohmann_json PRIVATE Threads::Threads)

target_include_directories(llama_cpp_tools
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

set_target_properties(llama_cpp_tools PROPERTIES
  VERSION ${PROJECT_VERSION}
  SOVERSION ${PROJECT_VERSION_MAJOR}
  CXX_EXTENSIONS OFF
)

option(BUILD_TESTS "Build tests" ON)
option(LCT_FETCH_TEST_DEPS "Fetch pinned Catch2 if it is not installed" OFF)
if(BUILD_TESTS)
  find_package(Catch2 3 CONFIG QUIET)
  if(NOT Catch2_FOUND)
    if(NOT LCT_FETCH_TEST_DEPS)
      message(FATAL_ERROR "Catch2 3 is required for tests; install it, set -DLCT_FETCH_TEST_DEPS=ON, or set -DBUILD_TESTS=OFF")
    endif()
    include(FetchContent)
    FetchContent_Declare(Catch2
      GIT_REPOSITORY https://github.com/catchorg/Catch2.git
      GIT_TAG fa43b77429ba76c462b1898d6cd2f2d7a9416b14 # v3.7.1
    )
    FetchContent_MakeAvailable(Catch2)
  endif()

  enable_testing()
  add_executable(tests tests/tests.cpp)
  target_link_libraries(tests PRIVATE llama_cpp_tools Catch2::Catch2WithMain Threads::Threads)
  add_test(NAME llama_cpp_tools_tests COMMAND tests)
endif()

set(lct_cmake_dir "${CMAKE_INSTALL_LIBDIR}/cmake/llama-cpp-tools")
install(TARGETS llama_cpp_tools
  EXPORT llama_cpp_toolsTargets
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT llama_cpp_toolsTargets
  FILE llama_cpp_toolsTargets.cmake
  NAMESPACE llama_cpp_tools::
  DESTINATION "${lct_cmake_dir}"
)
configure_package_config_file(
  cmake/llama-cpp-toolsConfig.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/llama-cpp-toolsConfig.cmake"
  INSTALL_DESTINATION "${lct_cmake_dir}"
)
# Pre-1.0 minor releases may change API/ABI; don't claim cross-minor compatibility.
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/llama-cpp-toolsConfigVersion.cmake"
  VERSION "${PROJECT_VERSION}"
  COMPATIBILITY SameMinorVersion
)
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/llama-cpp-toolsConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/llama-cpp-toolsConfigVersion.cmake"
  DESTINATION "${lct_cmake_dir}"
)

if(IS_ABSOLUTE "${CMAKE_INSTALL_LIBDIR}")
  set(LCT_PC_PREFIX "${CMAKE_INSTALL_PREFIX}")
  set(LCT_PC_LIBDIR "${CMAKE_INSTALL_LIBDIR}")
else()
  file(RELATIVE_PATH LCT_PC_PREFIX_RELATIVE
    "${CMAKE_INSTALL_FULL_LIBDIR}/pkgconfig" "${CMAKE_INSTALL_PREFIX}")
  set(LCT_PC_PREFIX "\${pcfiledir}/${LCT_PC_PREFIX_RELATIVE}")
  set(LCT_PC_LIBDIR "\${prefix}/${CMAKE_INSTALL_LIBDIR}")
endif()
if(IS_ABSOLUTE "${CMAKE_INSTALL_INCLUDEDIR}")
  set(LCT_PC_INCLUDEDIR "${CMAKE_INSTALL_INCLUDEDIR}")
else()
  set(LCT_PC_INCLUDEDIR "\${prefix}/${CMAKE_INSTALL_INCLUDEDIR}")
endif()
configure_file(cmake/llama-cpp-tools.pc.in llama-cpp-tools.pc @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/llama-cpp-tools.pc"
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig")

# Existing CPack metadata retained; distro packaging is a separate task.
set(CPACK_GENERATOR "DEB;RPM;TGZ")
set(CPACK_PACKAGE_NAME "llama-cpp-tools")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_CONTACT "alexanderlambrou0602@gmail.com")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "alexanderlambrou0602@gmail.com")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
include(CPack)
