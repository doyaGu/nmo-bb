# The block packs' tests and the tests of the programs that run documents.
# libnmo's test framework and the engine's fixtures come with their sources.
if(EMSCRIPTEN)
    add_link_options(-sNODERAWFS=1)
endif()
if(NMO_BUILD_SHARED)
    set(CMAKE_LINK_DEPENDS_NO_SHARED ON)
endif()
find_package(Python3 COMPONENTS Interpreter QUIET)
add_subdirectory(bb/unit)
add_subdirectory(run)

if(Python3_Interpreter_FOUND AND TARGET nmo_cli)
    set(_ballance_test_env "")
    if(NOT NMO_ENABLE_CHECKPOINTS OR NOT TARGET nmo_physics_ivp)
        set(_ballance_test_env "NMO_TEST_PHYSICS=0")
    endif()
    add_test(NAME test_ballance_tools
        COMMAND ${CMAKE_COMMAND} -E env ${_ballance_test_env}
                "NMO_TEST_CLI=$<TARGET_FILE:nmo_cli>" "NMO_DATA_DIR=${NMO_CORE_SOURCE_DIR}/data"
                "PYTHONDONTWRITEBYTECODE=1"
                ${Python3_EXECUTABLE} -m unittest discover -s "${PROJECT_SOURCE_DIR}/apps/ballance/tests" -v)
endif()

option(NMO_TEST_SOURCE_CHECKS "Register checks that only inspect the source tree" ON)
if(NMO_TEST_SOURCE_CHECKS)
    include("${NMO_ENGINE_SOURCE_DIR}/tests/cmake/NmoSourceAudits.cmake")
    nmo_add_source_audits("${NMO_CORE_SOURCE_DIR}" "${NMO_ENGINE_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}")
endif()
