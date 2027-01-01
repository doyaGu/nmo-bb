# The block packs' tests.
# libnmo's test framework and the engine's fixtures come with their sources.
if(EMSCRIPTEN)
    add_link_options(-sNODERAWFS=1)
endif()
if(NMO_BUILD_SHARED)
    set(CMAKE_LINK_DEPENDS_NO_SHARED ON)
endif()
find_package(Python3 COMPONENTS Interpreter QUIET)
add_subdirectory(bb/unit)

option(NMO_TEST_SOURCE_CHECKS "Register checks that only inspect the source tree" ON)
if(NMO_TEST_SOURCE_CHECKS)
    include("${NMO_ENGINE_SOURCE_DIR}/tests/cmake/NmoSourceAudits.cmake")
    nmo_add_source_audits("${NMO_CORE_SOURCE_DIR}" "${NMO_ENGINE_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}")
endif()
