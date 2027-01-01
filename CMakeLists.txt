cmake_minimum_required(VERSION 3.15)

project(libnmo-bb
    VERSION 0.3.0
    DESCRIPTION "Virtools building blocks for the libnmo behavior engine, and the programs that run documents"
    LANGUAGES C
)

set(NMO_BB_IS_TOP_LEVEL OFF)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(NMO_BB_IS_TOP_LEVEL ON)
endif()

option(NMO_BUILD_TESTS "Build unit tests" ON)
option(NMO_BUILD_TOOLS "Build the program nmo with `behavior run`" ON)
option(NMO_BUILD_EXAMPLES "Build examples" OFF)
set(_nmo_web_default OFF)
if(EMSCRIPTEN)
    set(_nmo_web_default ON)
endif()
option(NMO_PLAYER "Build nmo's player (apps/web: the web player under Emscripten; a window or headless elsewhere)" ${_nmo_web_default})

include(cmake/LibnmoEngine.cmake)
include(GNUInstallDirs)
find_package(Threads REQUIRED)

add_subdirectory(src/bb)
if(NOT NMO_USE_INSTALLED)
    # The programs use libnmo's CLI and platform layer, which no package installs
    add_subdirectory(run)
    if(NMO_PLAYER)
        add_subdirectory(apps/web)
    endif()
endif()

# Headers and the CMake package: find_package(libnmo-bb) provides nmo::bb_<pack>
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} FILES_MATCHING PATTERN "*.h")
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})
include(CMakePackageConfigHelpers)
set(_nmo_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/libnmo-bb")
install(EXPORT libnmo-bbTargets NAMESPACE nmo:: DESTINATION ${_nmo_package_dir})
configure_package_config_file(cmake/libnmo-bbConfig.cmake.in
    "${PROJECT_BINARY_DIR}/libnmo-bbConfig.cmake" INSTALL_DESTINATION ${_nmo_package_dir})
write_basic_package_version_file("${PROJECT_BINARY_DIR}/libnmo-bbConfigVersion.cmake"
    COMPATIBILITY SameMinorVersion)
install(FILES "${PROJECT_BINARY_DIR}/libnmo-bbConfig.cmake"
    "${PROJECT_BINARY_DIR}/libnmo-bbConfigVersion.cmake" DESTINATION ${_nmo_package_dir})

if(NMO_BUILD_TESTS AND NMO_BB_IS_TOP_LEVEL AND NOT NMO_USE_INSTALLED)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NMO_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
