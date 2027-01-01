/**
 * @file physics_internal.h
 * @brief Internal helpers shared across the physics runtime translation units.
 */

#ifndef BB_PHYSICS_PHYSICS_INTERNAL_H
#define BB_PHYSICS_PHYSICS_INTERNAL_H

#include "manager_state.h"
#include "engine/sdk/nmo_engine_block.h"
#include "core/nmo_allocator_util.h"
#include "core/nmo_math.h"
#include "core/nmo_rotation.h"
#include "engine/nmo_world.h"
#include "engine/sdk/nmo_engine_attribute.h"

#include "format/nmo_object.h"
#include "object/builtin/nmo_mesh_schemas.h"
#include "object/nmo_class_ids.h"
#include "type/nmo_object_guids.h"
#include "type/nmo_type_guids.h"
#include "type/nmo_type_query.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static inline bb_physics_t *bb_physics_of(const nmo_engine_t *engine)
{
    return nmo_engine_pack_manager_state(engine, BB_PHYSICS_PACK_SLOT);
}

static inline const nmo_engine_physics_provider_t *bb_physics_provider_of(const nmo_engine_t *engine)
{
    const bb_physics_t *physics = bb_physics_of(engine);
    return physics && physics->provider.installed ? &physics->provider.callbacks : NULL;
}

static inline bool bb_physics_busy(const bb_physics_t *physics)
{
    return physics->active_call != NULL || physics->simulating || physics->releasing ||
           physics->inspecting_calls != 0 || physics->provider_callbacks != 0;
}

static inline int32_t bb_physics_object_index(const nmo_engine_t *engine, nmo_object_id_t entity)
{
    const bb_physics_t *physics = bb_physics_of(engine);
    const bb_physics_object_t *objects = NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects);
    if (!entity) return -1;
    for (uint8_t bucket = (uint8_t)entity; physics->body_index[bucket]; ++bucket) {
        unsigned i = physics->body_index[bucket] - 1u;
        if (objects[i].desc.entity == entity) return (int32_t)i;
    }
    for (size_t i = 128; i < physics->objects.count; i++) {
        if (objects[i].desc.entity == entity) {
            return (int32_t)i;
        }
    }
    return -1;
}

static inline int32_t bb_physics_live_object(const nmo_engine_t *engine, nmo_object_id_t entity)
{
    int32_t index = bb_physics_object_index(engine, entity);
    return index >= 0 && !NMO_ARRAY_DATA(bb_physics_object_t, &bb_physics_of(engine)->objects)[index].retiring
        ? index : -1;
}

static inline void bb_physics_reset_profiler(bb_physics_t *physics)
{
    physics->has_physics_calls = 0;
    physics->physicalize_calls = 0;
    physics->dephysicalize_calls = 0;
    physics->has_physics_time = 0.0f;
    physics->dephysicalize_time = 0.0f;
}

static inline bool bb_physics_has_surface(const nmo_engine_t *engine, const char *name)
{
#ifdef NMO_COW_ENABLED
    const bb_physics_t *physics = bb_physics_of(engine);
    for (size_t i = 0; i < physics->cached_count; ++i)
        if (!strcmp(physics->cached_names[i], name)) return true;
#endif
    for (size_t i = 0; i < bb_physics_of(engine)->surfaces.count; i++) {
        if (strcmp(nmo_engine_stored_data(engine, NMO_ARRAY_DATA(nmo_engine_stored_t, &bb_physics_of(engine)->surfaces)[i]), name) == 0) {
            return true;
        }
    }
    return false;
}

/* The world matrix of a live entity */
static inline bool bb_physics_world_of(const nmo_engine_t *engine, nmo_object_id_t id, nmo_matrix_t *out)
{
    return id != 0 && nmo_engine_entity_world_matrix(engine, id, &out->m[0][0]);
}

static inline nmo_vector_t bb_physics_row(const nmo_matrix_t *m, int row)
{
    return (nmo_vector_t){m->m[row][0], m->m[row][1], m->m[row][2]};
}

/* A direction of the entity's space in world space; as it is without an entity */
static inline nmo_vector_t bb_physics_direction_to_world(const nmo_engine_t *engine, nmo_object_id_t referential,
                                                         nmo_vector_t direction)
{
    nmo_matrix_t world;
    nmo_vector_t result = direction;
    if (bb_physics_world_of(engine, referential, &world)) {
        nmo_vector_transform_direction(&result, &world, &direction);
    }
    return result;
}

static inline nmo_vector_t bb_physics_to_world(nmo_engine_t *engine, nmo_object_id_t referential, nmo_vector_t p)
{
    nmo_vector_t world;
    nmo_engine_entity_transform_point(engine, referential, &p, false, &world);
    return world;
}

static inline void bb_physics_set3(float out[3], nmo_vector_t v)
{
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
}

void bb_physics_discard_calls(nmo_engine_t *engine, bb_physics_t *physics);
void bb_physics_clear_calls(nmo_engine_t *engine, bb_physics_t *physics, nmo_object_id_t behavior);
void bb_physics_free_object(nmo_engine_t *engine, bb_physics_object_t *object);
int32_t bb_physics_profiled_object(nmo_engine_t *engine, nmo_object_id_t entity);

void bb_physics_cancel_calls_on(nmo_engine_t *engine, bb_physics_t *physics, nmo_object_id_t entity);
void bb_physics_release_constraint(bb_physics_constraint_t *record,
                                    const nmo_engine_physics_provider_t *provider);
bool bb_physics_call_constraint(nmo_engine_t *engine, bb_physics_call_t *call,
                                 nmo_engine_physics_constraint_kind_t kind);
bool bb_physics_call_wake_up(nmo_engine_t *engine, int32_t node);
void bb_physics_clear_collision_surfaces(nmo_engine_t *engine, bb_physics_t *physics,
                                          const nmo_engine_physics_provider_t *provider);
bool bb_physics_call_delete_surfaces(nmo_engine_t *engine);

void bb_physics_init(nmo_engine_t *engine);
void bb_physics_manager_play(nmo_engine_t *engine, void *state);
void bb_physics_reset_world(nmo_engine_t *engine, bb_physics_world_reset_t mode);
void bb_physics_step(nmo_engine_t *engine);
void bb_physics_retire_physical_object(nmo_engine_t *engine, bb_physics_t *physics, nmo_object_id_t id);

#endif /* BB_PHYSICS_PHYSICS_INTERNAL_H */
