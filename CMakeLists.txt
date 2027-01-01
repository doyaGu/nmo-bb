cmake_minimum_required(VERSION 3.15)

project(nmo-bb
    VERSION 0.3.0
    DESCRIPTION "Virtools building blocks for the libnmo behavior engine"
    LANGUAGES C
)

set(NMO_BB_IS_TOP_LEVEL OFF)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(NMO_BB_IS_TOP_LEVEL ON)
endif()
set(NMO_BB_SOURCE_DIR "${PROJECT_SOURCE_DIR}" CACHE INTERNAL "The block packs' source tree")

option(NMO_BUILD_TESTS "Build unit tests" ON)
option(NMO_BUILD_EXAMPLES "Build examples" OFF)

set(NMO_IVP_SOURCE_DIR "" CACHE PATH "libivp source tree: builds the libivp physics provider (nmo_physics_ivp)")

include(cmake/NmoEngine.cmake)
include(GNUInstallDirs)
find_package(Threads REQUIRED)

add_subdirectory(src/bb)
if(NMO_IVP_SOURCE_DIR)
    add_subdirectory(src/physics_ivp)
endif()

# Headers and the CMake package: find_package(nmo-bb) provides nmo::bb_<pack>
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} FILES_MATCHING PATTERN "*.h")
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})
include(CMakePackageConfigHelpers)
set(_nmo_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/nmo-bb")
install(EXPORT nmo-bbTargets NAMESPACE nmo:: DESTINATION ${_nmo_package_dir})
configure_package_config_file(cmake/nmo-bbConfig.cmake.in
    "${PROJECT_BINARY_DIR}/nmo-bbConfig.cmake" INSTALL_DESTINATION ${_nmo_package_dir})
write_basic_package_version_file("${PROJECT_BINARY_DIR}/nmo-bbConfigVersion.cmake"
    COMPATIBILITY SameMinorVersion)
install(FILES "${PROJECT_BINARY_DIR}/nmo-bbConfig.cmake"
    "${PROJECT_BINARY_DIR}/nmo-bbConfigVersion.cmake" DESTINATION ${_nmo_package_dir})

if(NMO_BUILD_TESTS AND NMO_BB_IS_TOP_LEVEL AND NOT NMO_USE_INSTALLED)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NMO_BUILD_EXAMPLES AND NMO_BB_IS_TOP_LEVEL)
    add_subdirectory(examples)
endif()
