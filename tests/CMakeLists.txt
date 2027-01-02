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
    nmo_add_source_audits(
        SOURCES "${NMO_CORE_SOURCE_DIR}" "${NMO_ENGINE_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}"
        EXTRA_ENGINE_LAYERS bb physics_ivp
        EXTRA_ENGINE_HEADERS bb
        EXTRA_SDK_CONSUMERS "src/bb/"
    )
    add_test(NAME test_bb_boundary_audit
        COMMAND ${CMAKE_COMMAND}
                "-DBB_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
                "-DENGINE_SOURCE_DIR=${NMO_ENGINE_SOURCE_DIR}"
                "-DCORE_SOURCE_DIR=${NMO_CORE_SOURCE_DIR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/bb_boundary_audit.cmake")
endif()
