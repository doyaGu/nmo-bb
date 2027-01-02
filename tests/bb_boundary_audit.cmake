# Block-pack and IVP provider boundary audit
#
# Checks nmo-bb's own layering invariants:
# - Each pack under src/bb/<pack>/ is isolated from every other pack.
# - src/bb/ uses the public engine / engine SDK interfaces only (no eng_*
#   internals, no raw C heap calls, no cross-layer relative src/ includes).
# - src/physics_ivp/ consumes libnmo, nmo-engine and nmo-bb through public
#   headers only (no engine/sdk/ headers, no private src/ headers).
# - include/bb/ does not expose engine/sdk/ headers.
#
# Usage:
#   cmake -DBB_SOURCE_DIR=<nmo-bb root>
#         -DENGINE_SOURCE_DIR=<nmo-engine root>
#         -DCORE_SOURCE_DIR=<libnmo root>
#         -P bb_boundary_audit.cmake

if(NOT BB_SOURCE_DIR OR NOT ENGINE_SOURCE_DIR OR NOT CORE_SOURCE_DIR)
    message(FATAL_ERROR "BB_SOURCE_DIR, ENGINE_SOURCE_DIR and CORE_SOURCE_DIR are required")
endif()

get_filename_component(bb_src_abs "${BB_SOURCE_DIR}/src" ABSOLUTE)
get_filename_component(bb_inc_abs "${BB_SOURCE_DIR}/include" ABSOLUTE)
get_filename_component(engine_src_abs "${ENGINE_SOURCE_DIR}/src" ABSOLUTE)
get_filename_component(engine_inc_abs "${ENGINE_SOURCE_DIR}/include" ABSOLUTE)
get_filename_component(core_src_abs "${CORE_SOURCE_DIR}/src" ABSOLUTE)
get_filename_component(core_inc_abs "${CORE_SOURCE_DIR}/include" ABSOLUTE)

# 1. Pack-to-pack isolation under src/bb/<pack>/
set(pack_violations "")
file(GLOB pack_dirs LIST_DIRECTORIES true "${BB_SOURCE_DIR}/src/bb/*")
set(packs "")
foreach(pack_dir IN LISTS pack_dirs)
    if(IS_DIRECTORY "${pack_dir}")
        get_filename_component(pack "${pack_dir}" NAME)
        list(APPEND packs "${pack}")
    endif()
endforeach()
foreach(pack IN LISTS packs)
    file(GLOB_RECURSE pack_files "${BB_SOURCE_DIR}/src/bb/${pack}/*.c" "${BB_SOURCE_DIR}/src/bb/${pack}/*.h")
    foreach(pack_file IN LISTS pack_files)
        file(RELATIVE_PATH relative_path "${BB_SOURCE_DIR}" "${pack_file}")
        file(STRINGS "${pack_file}" include_lines REGEX "^[ \t]*#[ \t]*include[ \t]*\"")
        foreach(include_line IN LISTS include_lines)
            foreach(other IN LISTS packs)
                if(NOT other STREQUAL pack AND
                   (include_line MATCHES "\"bb/nmo_bb_${other}\\.h\"" OR
                    include_line MATCHES "\"(\\.\\./)+${other}/"))
                    string(APPEND pack_violations "  ${relative_path} (${pack}): ${include_line}\n")
                endif()
            endforeach()
        endforeach()
    endforeach()
endforeach()
if(pack_violations)
    message(FATAL_ERROR
        "BB boundary audit failed: block pack includes another pack\n${pack_violations}"
        "Keep block packs isolated; share common helpers through nmo-engine or bb_toolbox_compat.\n")
endif()

# 2. src/bb/ public engine boundary, allocator discipline, and relative include check
file(GLOB_RECURSE block_sources RELATIVE "${BB_SOURCE_DIR}"
    "${BB_SOURCE_DIR}/src/bb/*.c" "${BB_SOURCE_DIR}/src/bb/*.h")
set(block_boundary_violations "")
set(raw_heap_violations "")
set(cross_layer_src_violations "")
foreach(source IN LISTS block_sources)
    set(abs_source "${BB_SOURCE_DIR}/${source}")
    file(STRINGS "${abs_source}" eng_lines
        REGEX "(^|[^A-Za-z0-9_])eng_[A-Za-z0-9_]+|->[ \t]*(engine|node)([^A-Za-z0-9_]|$)|[.][.]/engine/|engine_internal|engine_block_util|bb_sdk[.]h")
    foreach(line IN LISTS eng_lines)
        string(APPEND block_boundary_violations "  ${source}: ${line}\n")
    endforeach()

    file(STRINGS "${abs_source}" heap_lines
        REGEX "(^|[^A-Za-z0-9_.>])(malloc|calloc|realloc|free)[ \t]*\\(")
    foreach(line IN LISTS heap_lines)
        if(line MATCHES "^[ \t]*(/[/*]|\\*|#)")
            continue()
        endif()
        string(STRIP "${line}" clean_line)
        string(APPEND raw_heap_violations "  ${source}: ${clean_line}\n")
    endforeach()

    file(STRINGS "${abs_source}" rel_includes REGEX "^[ \t]*#[ \t]*include[ \t]*\"[.].*\"")
    get_filename_component(source_dir "${abs_source}" DIRECTORY)
    foreach(inc_line IN LISTS rel_includes)
        if(NOT inc_line MATCHES "\"([^\"]+)\"")
            continue()
        endif()
        set(inc_path "${CMAKE_MATCH_1}")
        get_filename_component(resolved "${source_dir}/${inc_path}" ABSOLUTE)
        if(resolved MATCHES "^${bb_src_abs}/" AND NOT resolved MATCHES "^${bb_src_abs}/bb/")
            file(RELATIVE_PATH rel_resolved "${BB_SOURCE_DIR}" "${resolved}")
            string(APPEND cross_layer_src_violations "  ${source}: #include \"${inc_path}\" -> ${rel_resolved}\n")
        elseif(resolved MATCHES "^${engine_src_abs}/" OR resolved MATCHES "^${core_src_abs}/")
            string(APPEND cross_layer_src_violations "  ${source}: #include \"${inc_path}\" -> ${resolved}\n")
        endif()
    endforeach()
endforeach()
if(block_boundary_violations)
    message(FATAL_ERROR
        "Engine/BB boundary regression:\n${block_boundary_violations}"
        "Use the public nmo_engine_* / engine/sdk/ API instead of engine representation details.\n")
endif()
if(raw_heap_violations)
    message(FATAL_ERROR
        "BB allocator audit failed: raw C heap usage in src/bb/:\n${raw_heap_violations}"
        "Use the engine's world_allocator or host_allocator instead.\n")
endif()
if(cross_layer_src_violations)
    message(FATAL_ERROR
        "BB boundary audit failed: cross-layer private src/ include(s) in src/bb/:\n${cross_layer_src_violations}"
        "Use public headers under include/ instead.\n")
endif()

# 3. src/physics_ivp/ and include/bb/ public-header boundaries
file(GLOB_RECURSE ivp_sources RELATIVE "${BB_SOURCE_DIR}"
    "${BB_SOURCE_DIR}/src/physics_ivp/*.c" "${BB_SOURCE_DIR}/src/physics_ivp/*.h")
set(ivp_violations "")
foreach(source IN LISTS ivp_sources)
    set(abs_source "${BB_SOURCE_DIR}/${source}")
    get_filename_component(source_dir "${abs_source}" DIRECTORY)
    file(STRINGS "${abs_source}" include_lines REGEX "^[ \t]*#[ \t]*include[ \t]*[\"<]")
    foreach(line IN LISTS include_lines)
        if(line MATCHES "\"(\\.\\./)+(src/)?(engine|bb|run_host|sim_pool)/" OR
           line MATCHES "\"([^\"]*/)?engine/sdk/")
            string(APPEND ivp_violations "  ${source}: ${line}\n")
            continue()
        endif()
        if(line MATCHES "\"bb/" AND NOT line MATCHES "\"bb/nmo_[a-z0-9_]+\\.h\"")
            string(APPEND ivp_violations "  ${source}: ${line}\n")
            continue()
        endif()
        string(REGEX REPLACE "^[^\"<]*[\"<]([^\">]+)[\">].*$" "\\1" inc_path "${line}")
        foreach(base IN ITEMS "${source_dir}" "${bb_inc_abs}" "${engine_inc_abs}" "${core_inc_abs}"
                              "${engine_src_abs}" "${core_src_abs}")
            if(EXISTS "${base}/${inc_path}")
                get_filename_component(resolved "${base}/${inc_path}" ABSOLUTE)
                if(resolved MATCHES "^(${engine_src_abs}|${core_src_abs})/")
                    string(APPEND ivp_violations "  ${source}: ${line}\n")
                endif()
                break()
            endif()
        endforeach()
    endforeach()
endforeach()
if(ivp_violations)
    message(FATAL_ERROR
        "physics_ivp boundary regression:\n${ivp_violations}"
        "src/physics_ivp/ must consume libnmo, nmo-engine, and nmo-bb through public headers only.\n")
endif()

file(GLOB_RECURSE bb_public_headers RELATIVE "${BB_SOURCE_DIR}" "${BB_SOURCE_DIR}/include/bb/*.h")
set(bb_header_violations "")
foreach(header IN LISTS bb_public_headers)
    file(STRINGS "${BB_SOURCE_DIR}/${header}" sdk_lines
        REGEX "^[ \t]*#[ \t]*include[ \t]*\"([^\"]*/)?engine/sdk/")
    foreach(line IN LISTS sdk_lines)
        string(APPEND bb_header_violations "  ${header}: ${line}\n")
    endforeach()
endforeach()
if(bb_header_violations)
    message(FATAL_ERROR
        "BB public header boundary regression:\n${bb_header_violations}"
        "Public headers under include/bb/ must not include engine/sdk/ headers.\n")
endif()

list(LENGTH block_sources block_count)
list(LENGTH ivp_sources ivp_count)
message(STATUS "BB boundary audit passed (${block_count} bb files, ${ivp_count} physics_ivp files)")
