/** @file manager.c Physics world lifecycle, provider dispatch and deferred bindings. */

#include "physics_internal.h"

/* CKIpionManager: its state is the manager's */
#ifdef NMO_HAS_CHECKPOINTS
static nmo_engine_checkpoint_binding_t physics_checkpoint_binding(const void *state);
#endif
static void physics_manager_destroy(nmo_engine_t *engine, void *state);
static void physics_manager_end(nmo_engine_t *engine, void *state);
static void physics_manager_post_process(nmo_engine_t *engine, void *state);
static void physics_manager_post_reset(nmo_engine_t *engine, void *state);
static void physics_manager_sequence_to_be_deleted(nmo_engine_t *engine, void *state,
                                                   const nmo_object_id_t *ids, size_t count);

static void physics_manager_diagnose(const nmo_engine_t *engine, const void *state,
                                     nmo_engine_diagnostic_summary_t *out);

#ifdef NMO_COW_ENABLED
#define BB_PHYSICS_TRANSFER(v, field) (v)->visit((v), &(field), sizeof(field))

static void visit_physics(const nmo_engine_t *engine, const void *state, nmo_engine_transfer_visitor_t *v)
{
    const bb_physics_t *physics = state;
    v->sample(v, &physics->has_physics_time, sizeof(physics->has_physics_time));
    v->sample(v, &physics->dephysicalize_time, sizeof(physics->dephysicalize_time));
    BB_PHYSICS_TRANSFER(v, physics->objects.count);
    BB_PHYSICS_TRANSFER(v, physics->body_index);
    BB_PHYSICS_TRANSFER(v, physics->contacts.count);
    BB_PHYSICS_TRANSFER(v, physics->cached_count);
    for (size_t i = 0; i < BB_PHYSICS_SHAPE_SLOTS; ++i) BB_PHYSICS_TRANSFER(v, physics->shape_slots[i]);
    for (size_t i = 0; i < BB_PHYSICS_SURFACE_NAMES; ++i) BB_PHYSICS_TRANSFER(v, physics->cached_names[i]);
    const bb_physics_contacts_t *items = NMO_ARRAY_DATA(bb_physics_contacts_t, &physics->contacts);
    for (size_t i = 0; i < physics->contacts.capacity; ++i) {
        v->visit(v, &items[i], offsetof(bb_physics_contacts_t, groups));
        BB_PHYSICS_TRANSFER(v, items[i].group_count);
        BB_PHYSICS_TRANSFER(v, items[i].alive);
        BB_PHYSICS_TRANSFER(v, items[i].local);
        if (i < physics->contacts.count && items[i].groups.value)
            v->visit(v, nmo_engine_stored_data(engine, items[i].groups),
                     (size_t)items[i].group_count * sizeof(bb_contact_group_t));
    }
    /* Retain local blob handles. Resolve provider bindings against the packet.
     * The pose and flags following the handle are scalar rollback state. */
    const bb_physics_object_t *objects = NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects);
    for (size_t i = 0; i < physics->objects.capacity; ++i) {
        const bb_physics_object_t *obj = &objects[i];
        v->visit(v, &obj->desc, offsetof(nmo_engine_physics_object_t, convex));
        BB_PHYSICS_TRANSFER(v, obj->desc.convex_count);
        BB_PHYSICS_TRANSFER(v, obj->desc.concave_count);
        v->visit(v, &obj->desc.scale, sizeof(obj->desc) - offsetof(nmo_engine_physics_object_t, scale));
        BB_PHYSICS_TRANSFER(v, obj->shape_slot);
        BB_PHYSICS_TRANSFER(v, obj->ball_count);
        v->constraint(v, &obj->handle);
        BB_PHYSICS_TRANSFER(v, obj->fallback_pose);
        BB_PHYSICS_TRANSFER(v, obj->fallback_pose_frame);
        BB_PHYSICS_TRANSFER(v, obj->has_fallback_pose);
        BB_PHYSICS_TRANSFER(v, obj->listening);
        BB_PHYSICS_TRANSFER(v, obj->retiring);
    }
    BB_PHYSICS_TRANSFER(v, physics->listeners.count);
    v->visit(v, physics->listeners.data, physics->listeners.capacity * sizeof(bb_physics_listener_t));
    BB_PHYSICS_TRANSFER(v, physics->constraints.count);
    const bb_physics_constraint_t *slots = NMO_ARRAY_DATA(bb_physics_constraint_t, &physics->constraints);
    for (size_t i = 0; i < physics->constraints.capacity; ++i) {
        BB_PHYSICS_TRANSFER(v, slots[i].desc);
        v->constraint(v, &slots[i].handle);
        BB_PHYSICS_TRANSFER(v, slots[i].block_node);
        BB_PHYSICS_TRANSFER(v, slots[i].alive);
        BB_PHYSICS_TRANSFER(v, slots[i].release_pending);
    }
    BB_PHYSICS_TRANSFER(v, physics->records.count);
    v->visit(v, physics->records.data, physics->records.capacity * sizeof(bb_contact_record_t));
}
#endif

static const nmo_engine_manager_desc_t physics_manager = {
#ifdef NMO_COW_ENABLED
    .visit_transfer = visit_physics,
#endif
    .name = "Ipion Manager",
    .state_size = sizeof(bb_physics_t),
    .pack_slot = BB_PHYSICS_PACK_SLOT,
    .diagnose = physics_manager_diagnose,
#ifdef NMO_COW_ENABLED
    .transfer_fields = {
        {offsetof(bb_physics_t, time), sizeof(double)},
        {offsetof(bb_physics_t, gravity), offsetof(bb_physics_t, has_physics_time) - offsetof(bb_physics_t, gravity)}
    },
#endif
    .end = physics_manager_end,
    .destroy = physics_manager_destroy,
    .post_process = physics_manager_post_process,
    .post_reset = physics_manager_post_reset,
    .play = bb_physics_manager_play,
    .sequence_to_be_deleted = physics_manager_sequence_to_be_deleted,
#ifdef NMO_HAS_CHECKPOINTS
    .checkpoint_binding = physics_checkpoint_binding,
#endif
};


static void cancel_behavior_calls(nmo_engine_t *engine, nmo_engine_stored_t cursor, nmo_object_id_t behavior)
{
    while (cursor.value) {
        bb_physics_call_t *call = nmo_engine_stored_data(engine, cursor);
        if (behavior == 0 || call->behavior == behavior) call->cancelled = true;
        cursor = call->next;
    }
}

static void discard_cancelled_calls(nmo_engine_t *engine, bb_physics_calls_t *queue)
{
    nmo_engine_stored_t *next = &queue->head;
    queue->tail = (nmo_engine_stored_t){0};
    while (next->value) {
        nmo_engine_stored_t current = *next;
        bb_physics_call_t *call = nmo_engine_stored_data(engine, current);
        if (call->cancelled) {
            *next = call->next;
            nmo_engine_free_stored(engine, current);
        } else {
            queue->tail = current;
            next = &call->next;
        }
    }
}

void bb_physics_discard_calls(nmo_engine_t *engine, bb_physics_t *physics)
{
    if (physics->inspecting_calls != 0) return;
    discard_cancelled_calls(engine, &physics->calls);
    discard_cancelled_calls(engine, &physics->call_batch);
}

void bb_physics_clear_calls(nmo_engine_t *engine, bb_physics_t *physics, nmo_object_id_t behavior)
{
    for (bb_physics_active_t *a = physics->active_call; a; a = a->previous)
        if (!behavior || a->call->behavior == behavior) a->call->cancelled = true;
    cancel_behavior_calls(engine, physics->calls.head, behavior);
    cancel_behavior_calls(engine, physics->call_batch.head, behavior);
    bb_physics_discard_calls(engine, physics);
}

void bb_physics_free_object(nmo_engine_t *engine, bb_physics_object_t *object)
{
    /* Transfer visits dormant capacity, including failed creations and resets. */
    object->handle = NULL;
#ifdef NMO_COW_ENABLED
    if (object->shape_slot) {
        bb_physics_of(engine)->shape_slots[object->shape_slot - 1].used = false;
        return;
    }
#endif
    nmo_engine_free_stored(engine, object->meshes);
    nmo_engine_free_stored(engine, object->balls);
    nmo_engine_free_stored(engine, object->surface);
    nmo_engine_free_stored(engine, object->group);
}

void bb_physics_init(nmo_engine_t *engine)
{
    bb_physics_t *physics = bb_physics_of(engine);
    physics->allocator = nmo_engine_world_allocator(engine);
    physics->gravity[0] = 0.0f;
    physics->gravity[1] = -9.81f;
    physics->gravity[2] = 0.0f;
    physics->time_factor = 0.001f; /* ms to s */
}

static void physics_destroy(nmo_engine_t *engine)
{
    bb_physics_t *physics = bb_physics_of(engine);
    for (size_t i = 0; i < physics->objects.count; i++) {
        bb_physics_free_object(engine, &NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[i]);
    }
    nmo_array_dispose(&physics->objects);
    nmo_array_dispose(&physics->constraints);
    bb_physics_clear_calls(engine, physics, 0);
    for (size_t i = 0; i < physics->surfaces.count; i++) {
        nmo_engine_free_stored(engine, NMO_ARRAY_DATA(nmo_engine_stored_t, &physics->surfaces)[i]);
    }
    nmo_array_dispose(&physics->surfaces);
    for (size_t i = 0; i < physics->contacts.count; i++) {
        nmo_engine_free_stored(engine, NMO_ARRAY_DATA(bb_physics_contacts_t, &physics->contacts)[i].groups);
    }
    nmo_array_dispose(&physics->listeners);
    nmo_array_dispose(&physics->contacts);
    nmo_array_dispose(&physics->records);
}


int32_t bb_physics_profiled_object(nmo_engine_t *engine, nmo_object_id_t entity)
{
    bb_physics_t *physics = bb_physics_of(engine);
    uint64_t before = 0, after = 0;
    nmo_engine_block_t block = {engine, 0};
    bool timed = nmo_engine_block_monotonic_ns(&block, &before);
    physics->has_physics_calls++;
    int32_t index = bb_physics_live_object(engine, entity);
    if (timed && nmo_engine_block_monotonic_ns(&block, &after) && after >= before) {
        float elapsed = (float)((double)(after - before) / 1000000.0);
        physics->dephysicalize_time = elapsed;
        if (elapsed > physics->has_physics_time) physics->has_physics_time = elapsed;
    }
    return index;
}

void nmo_engine_set_physics_provider(nmo_engine_t *engine,
                                     const nmo_engine_physics_provider_t *provider)
{
    nmo_engine_set_physics_provider_with_lifecycle(engine, provider, NULL);
}

void nmo_engine_set_physics_provider_with_lifecycle(
    nmo_engine_t *engine, const nmo_engine_physics_provider_t *provider,
    const nmo_engine_physics_world_lifecycle_t *lifecycle)
{
    (void)nmo_engine_replace_physics_provider(engine, provider, lifecycle);
}

nmo_status_t nmo_engine_replace_physics_provider(
    nmo_engine_t *engine, const nmo_engine_physics_provider_t *provider,
    const nmo_engine_physics_world_lifecycle_t *lifecycle)
{
    return nmo_engine_replace_physics_provider_ex(engine, provider, lifecycle, NULL);
}

static nmo_status_t replace_provider(
    nmo_engine_t *engine, const nmo_engine_physics_provider_t *provider,
    const nmo_engine_physics_world_lifecycle_t *lifecycle,
    const nmo_engine_physics_provider_extensions_t *extensions,
    const nmo_engine_checkpoint_provider_t *checkpoints)
{
    if (engine == NULL) return NMO_ERR_INVALID_ARGUMENT;
    if (!nmo_engine_is(engine, NMO_ENGINE_ON_OWNER_THREAD)) return NMO_ERR_INVALID_STATE;
    bb_physics_t *physics = bb_physics_of(engine);
    if (physics == NULL) return NMO_ERR_NOT_SUPPORTED;
    if (!nmo_engine_is(engine, NMO_ENGINE_IDLE) || physics->resetting || physics->changing_provider ||
        bb_physics_busy(physics)) return NMO_ERR_INVALID_STATE;
    if (provider == NULL && !physics->provider.installed) return NMO_OK;

    const nmo_engine_physics_provider_t next = provider != NULL ? *provider : (nmo_engine_physics_provider_t){0};
    nmo_engine_physics_provider_extensions_t next_extensions = {0};
    if (provider != NULL && extensions != NULL) {
        const size_t prefix = offsetof(nmo_engine_physics_provider_extensions_t, push_core) +
                              sizeof(extensions->push_core);
        if (extensions->struct_size < prefix) return NMO_ERR_INVALID_ARGUMENT;
        next_extensions.struct_size = sizeof(next_extensions);
        next_extensions.push_core = extensions->push_core;
        const size_t with_core_point = offsetof(nmo_engine_physics_provider_extensions_t, core_point_to_world) +
                                       sizeof(extensions->core_point_to_world);
        if (extensions->struct_size >= with_core_point) {
            next_extensions.core_point_to_world = extensions->core_point_to_world;
        }
        const size_t with_world_f64 = offsetof(nmo_engine_physics_provider_extensions_t, push_world_f64) +
                                      sizeof(extensions->push_world_f64);
        if (extensions->struct_size >= with_world_f64) {
            next_extensions.core_point_to_world_f64 = extensions->core_point_to_world_f64;
            next_extensions.push_world_f64 = extensions->push_world_f64;
        }
        const size_t with_core_pose = offsetof(nmo_engine_physics_provider_extensions_t, read_core_pose) +
                                      sizeof(extensions->read_core_pose);
        if (extensions->struct_size >= with_core_pose) {
            next_extensions.read_core_pose = extensions->read_core_pose;
        }
        const size_t with_apply_impulse = offsetof(nmo_engine_physics_provider_extensions_t, apply_impulse) +
                                          sizeof(extensions->apply_impulse);
        if (extensions->struct_size >= with_apply_impulse) {
            next_extensions.apply_impulse = extensions->apply_impulse;
        }
        const size_t with_publication = offsetof(nmo_engine_physics_provider_extensions_t, publish_poses) +
                                        sizeof(extensions->publish_poses);
        if (extensions->struct_size >= with_publication) {
            next_extensions.publish_poses = extensions->publish_poses;
        }
    }
    nmo_engine_physics_world_lifecycle_t hooks = {0};
    if (provider != NULL && lifecycle != NULL && lifecycle->open_world != NULL &&
        lifecycle->close_world != NULL) {
        hooks = *lifecycle;
    }
    const bool was_open = physics->world_open;
    nmo_engine_enter_callback(engine);
    physics->changing_provider = true;
    if (was_open) bb_physics_reset_world(engine, BB_PHYSICS_WORLD_RESET_RETIRE);
    if (!nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN)) {
        physics->provider = (nmo_engine_physics_provider_registration_t){
            .installed = provider != NULL,
            .callbacks = next,
            .extensions = next_extensions,
            .lifecycle = hooks,
            .checkpoints = checkpoints,
        };
        physics->legacy_reset_on_play = false;
        if (was_open) bb_physics_manager_play(engine, physics);
    }
    physics->changing_provider = false;
    nmo_engine_leave_callback(engine);
    return nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN) ? NMO_ERR_INVALID_STATE : NMO_OK;
}

nmo_status_t nmo_engine_replace_physics_provider_ex(
    nmo_engine_t *engine, const nmo_engine_physics_provider_t *provider,
    const nmo_engine_physics_world_lifecycle_t *lifecycle,
    const nmo_engine_physics_provider_extensions_t *extensions) {
    return replace_provider(engine, provider, lifecycle, extensions, NULL);
}

#ifdef NMO_HAS_CHECKPOINTS
nmo_status_t nmo_engine_replace_physics_checkpoint_provider(
    nmo_engine_t *engine, const nmo_engine_physics_provider_t *provider,
    const nmo_engine_physics_world_lifecycle_t *lifecycle,
    const nmo_engine_physics_provider_extensions_t *extensions,
    const nmo_engine_checkpoint_provider_t *checkpoints) {
    return replace_provider(engine, provider, lifecycle, extensions, checkpoints);
}
#endif

bool nmo_engine_set_physics_delta(nmo_engine_t *engine, const void *user_data, float delta_ms)
{
    if (!engine || !nmo_engine_is(engine, NMO_ENGINE_ON_OWNER_THREAD) || nmo_engine_is(engine, NMO_ENGINE_STEPPING) ||
        !isfinite(delta_ms) || delta_ms <= 0) return false;
    bb_physics_t *physics = bb_physics_of(engine);
    if (!physics || !physics->provider.installed || physics->provider.callbacks.user_data != user_data ||
        bb_physics_busy(physics)) return false;
    physics->delta = delta_ms;
    return true;
}

nmo_status_t nmo_engine_release_physics_provider(nmo_engine_t *engine, const void *user_data)
{
    if (engine == NULL) return NMO_ERR_INVALID_ARGUMENT;
    if (!nmo_engine_is(engine, NMO_ENGINE_ON_OWNER_THREAD)) return NMO_ERR_INVALID_STATE;
    const bb_physics_t *physics = bb_physics_of(engine);
    if (physics == NULL || !physics->provider.installed || physics->provider.callbacks.user_data != user_data) {
        return NMO_ERR_NOT_FOUND;
    }
    return nmo_engine_replace_physics_provider(engine, NULL, NULL);
}


static void export_object(const nmo_engine_t *engine, const bb_physics_object_t *object,
                          nmo_engine_physics_object_t *out)
{
    *out = object->desc;
#ifdef NMO_COW_ENABLED
    if (object->shape_slot) {
        const bb_shape_slot_t *slot = &bb_physics_of(engine)->shape_slots[object->shape_slot - 1];
        out->convex = slot->meshes;
        out->concave = slot->meshes + out->convex_count;
        out->collision_surface = slot->surface;
        out->collision_group = slot->group;
        return;
    }
#endif
    out->convex = nmo_engine_stored_data(engine, object->meshes);
    out->concave = out->convex ? out->convex + out->convex_count : NULL;
    out->collision_surface = nmo_engine_stored_data(engine, object->surface);
    out->collision_group = nmo_engine_stored_data(engine, object->group);
}

bool nmo_engine_physics_object(const nmo_engine_t *engine, nmo_object_id_t entity,
                               nmo_engine_physics_object_t *out)
{
    int32_t index = bb_physics_of(engine) != NULL ? bb_physics_object_index(engine, entity) : -1;
    if (index >= 0 && out != NULL) {
        export_object(engine, &NMO_ARRAY_DATA(bb_physics_object_t, &bb_physics_of(engine)->objects)[index], out);
    }
    return index >= 0;
}

int32_t nmo_engine_physics_balls(const nmo_engine_t *engine, nmo_object_id_t entity,
                                 const nmo_engine_physics_ball_t **out)
{
    int32_t index = bb_physics_of(engine) != NULL ? bb_physics_object_index(engine, entity) : -1;
    const bb_physics_object_t *object = index >= 0 ? &NMO_ARRAY_DATA(bb_physics_object_t, &bb_physics_of(engine)->objects)[index] : NULL;
#ifdef NMO_COW_ENABLED
    if (object && object->shape_slot) {
        const bb_shape_slot_t *slot = &bb_physics_of(engine)->shape_slots[object->shape_slot - 1];
        if (out) *out = object->ball_count ? &slot->sphere : NULL;
        return object->ball_count;
    }
#endif
    if (out != NULL) *out = object != NULL ? nmo_engine_stored_data(engine, object->balls) : NULL;
    return object != NULL ? object->ball_count : 0;
}

int32_t nmo_engine_physics_object_count(const nmo_engine_t *engine)
{
    return bb_physics_of(engine) != NULL ? (int32_t)bb_physics_of(engine)->objects.count : 0;
}

bool nmo_engine_physics_object_at(const nmo_engine_t *engine, int32_t index,
                                  nmo_engine_physics_object_t *out)
{
    if (bb_physics_of(engine) == NULL || index < 0 || (size_t)index >= bb_physics_of(engine)->objects.count) {
        return false;
    }
    if (out != NULL) {
        export_object(engine, &NMO_ARRAY_DATA(bb_physics_object_t, &bb_physics_of(engine)->objects)[index], out);
    }
    return true;
}

int32_t nmo_engine_physics_constraint_count(const nmo_engine_t *engine)
{
    return bb_physics_of(engine) != NULL ? (int32_t)bb_physics_of(engine)->constraints.count : 0;
}

bool nmo_engine_physics_constraint(const nmo_engine_t *engine, int32_t index,
                                   nmo_engine_physics_constraint_t *out)
{
    if (bb_physics_of(engine) == NULL || index < 0 ||
        (size_t)index >= bb_physics_of(engine)->constraints.count) {
        return false;
    }
    if (out != NULL) {
        *out = NMO_ARRAY_DATA(bb_physics_constraint_t, &bb_physics_of(engine)->constraints)[index].desc;
    }
    return true;
}

void nmo_engine_physics_gravity(const nmo_engine_t *engine, float out[3])
{
    for (int k = 0; k < 3; k++) {
        out[k] = bb_physics_of(engine) != NULL ? bb_physics_of(engine)->gravity[k] : 0.0f;
    }
}


#ifdef NMO_HAS_CHECKPOINTS
static nmo_engine_checkpoint_binding_t physics_checkpoint_binding(const void *state)
{
    const bb_physics_t *physics = state;
    const nmo_engine_physics_provider_registration_t *provider = &physics->provider;
    const bool quiescent = !physics->changing_provider && !physics->resetting && !bb_physics_busy(physics);
    if (!provider->installed) {
        return (nmo_engine_checkpoint_binding_t){
            .kind = NMO_CHECKPOINT_BINDING_ABSENT,
            .quiescent = quiescent,
            .ready = quiescent,
        };
    }
    const nmo_engine_checkpoint_provider_t *ops = provider->checkpoints;
    if (!ops || !ops->ready || !ops->capture || !ops->belongs || !ops->matches ||
        !ops->bytes || !ops->workspace_bytes || !ops->prepare || !ops->abort ||
        !ops->commit || !ops->destroy) {
        return (nmo_engine_checkpoint_binding_t){
            .kind = NMO_CHECKPOINT_BINDING_UNSUPPORTED,
            .quiescent = quiescent,
            .ready = false,
        };
    }
    return (nmo_engine_checkpoint_binding_t){
        .kind = NMO_CHECKPOINT_BINDING_CAPABLE,
        .ops = ops,
        .provider = provider->callbacks.user_data,
        .quiescent = quiescent,
        .ready = quiescent && (!physics->world_open || ops->ready(provider->callbacks.user_data)),
    };
}
#endif

static void physics_manager_destroy(nmo_engine_t *engine, void *state)
{
    (void)state;
    physics_destroy(engine);
}

static void physics_manager_end(nmo_engine_t *engine, void *state)
{
    bb_physics_reset_world(engine, BB_PHYSICS_WORLD_RESET_RETIRE);
    bb_physics_t *physics = state;
    physics->provider = (nmo_engine_physics_provider_registration_t){0};
}

static void physics_manager_post_process(nmo_engine_t *engine, void *state)
{
    (void)state;
    bb_physics_step(engine);
}

static void physics_manager_post_reset(nmo_engine_t *engine, void *state)
{
    (void)state;
    bb_physics_reset_world(engine, BB_PHYSICS_WORLD_RESET_CLOSE);
}

void bb_physics_manager_play(nmo_engine_t *engine, void *state)
{
    (void)engine;
    bb_physics_t *physics = state;
    if (physics->world_open || physics->resetting) return;
    physics->world_open = true;
    physics->provider_callbacks++;
    const nmo_engine_physics_provider_registration_t *provider = &physics->provider;
    if (provider->lifecycle.open_world != NULL) {
        provider->lifecycle.open_world(provider->callbacks.user_data);
    } else if (physics->legacy_reset_on_play && provider->callbacks.reset != NULL) {
        provider->callbacks.reset(provider->callbacks.user_data);
    }
    physics->provider_callbacks--;
    physics->legacy_reset_on_play = false;
}

static void physics_manager_sequence_to_be_deleted(nmo_engine_t *engine, void *state,
                                                   const nmo_object_id_t *ids, size_t count)
{
    bb_physics_t *physics = state;
    for (size_t i = 0; i < count; i++) {
        int32_t node = nmo_engine_find_node(engine, ids[i]);
        if (node < 0) {
            bb_physics_retire_physical_object(engine, physics, ids[i]);
            continue;
        }
        bb_physics_clear_calls(engine, physics, ids[i]);
        nmo_engine_block_t block = {engine, node};
        nmo_engine_block_callback_fn callback = nmo_engine_block_callback(&block);
        const nmo_engine_physics_block_callbacks_t *callbacks = &physics->callbacks;
        if (callback != NULL && (callback == callbacks->constraint || callback == callbacks->ball_joint ||
            callback == callbacks->collision || callback == callbacks->contact || callback == callbacks->buoyancy)) {
            nmo_engine_block_notify(&block, NMO_ENGINE_MSG_RESET);
        }
    }
}

nmo_status_t nmo_engine_physics_add_manager(nmo_engine_t *engine,
    const nmo_engine_physics_block_callbacks_t *callbacks)
{
    if (engine == NULL || callbacks == NULL) {
        return NMO_ERR_INVALID_ARGUMENT;
    }
    if (!nmo_engine_is(engine, NMO_ENGINE_ON_OWNER_THREAD)) return NMO_ERR_INVALID_STATE;
    bool added = bb_physics_of(engine) != NULL;
    nmo_status_t status = nmo_engine_register_manager(engine, &physics_manager, NULL, NULL);
    if (status == NMO_OK && !added) {
        bb_physics_init(engine);
        bb_physics_of(engine)->callbacks = *callbacks;
    }
    return status;
}

static void physics_manager_diagnose(const nmo_engine_t *engine, const void *state,
                                     nmo_engine_diagnostic_summary_t *out)
{
    (void)state;
    int32_t joints = nmo_engine_physics_constraint_count(engine);
    out->joint_count = joints > 0 ? (uint32_t)joints : 0u;
}
