# The engine, and libnmo through it, unless a project around this one has them.
# LIBNMO_ENGINE_REVISION names the revision of the engine the packs build with;
# the engine names libnmo's. See the engine's cmake/Libnmo.cmake for the two
# ways to get them: sources (default, which tests and programs need) or
# NMO_USE_INSTALLED=ON.
if(TARGET nmo_engine)
    return()
endif()
option(NMO_USE_INSTALLED "Build against installed libnmo packages instead of their sources (no tests, no tools)" OFF)

if(NMO_USE_INSTALLED)
    find_package(libnmo-engine 0.3 CONFIG REQUIRED COMPONENTS engine)
    include("${libnmo_DIR}/NmoBuildSettings.cmake")
    include("${libnmo_DIR}/NmoSharedLibrary.cmake")
    set_target_properties(nmo::engine PROPERTIES IMPORTED_GLOBAL TRUE)
    add_library(nmo_engine ALIAS nmo::engine)
    return()
endif()

include("${CMAKE_CURRENT_LIST_DIR}/NmoSourceDependency.cmake")
nmo_source_dependency(libnmo-engine NMO_ENGINE_SOURCE "${CMAKE_CURRENT_LIST_DIR}/../LIBNMO_ENGINE_REVISION")
include("${NMO_ENGINE_SOURCE}/cmake/Libnmo.cmake")
add_subdirectory("${NMO_ENGINE_SOURCE}" "${CMAKE_BINARY_DIR}/libnmo-engine")
