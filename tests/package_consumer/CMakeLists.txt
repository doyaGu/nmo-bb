# Builds against installed libnmo, engine and block pack packages to check them.
#   cmake -S tests/package_consumer -B <dir> -DCMAKE_PREFIX_PATH=<install prefix>
cmake_minimum_required(VERSION 3.15...3.31)
project(libnmo_bb_package_consumer LANGUAGES C)

# The packs through libnmo's own package, as components of it
find_package(libnmo 0.3 CONFIG REQUIRED COMPONENTS engine bb_virtools bb_terratools bb_physics)

add_executable(example_behavior_engine "${CMAKE_CURRENT_SOURCE_DIR}/../../examples/behavior_engine_example.c")
target_link_libraries(example_behavior_engine PRIVATE nmo::engine nmo::bb_virtools)
set_target_properties(example_behavior_engine PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)

enable_testing()
add_test(NAME example_behavior_engine COMMAND example_behavior_engine
    "${CMAKE_CURRENT_SOURCE_DIR}/../fixtures/mesh-material-slots.nmo")
