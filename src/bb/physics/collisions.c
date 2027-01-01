/** @file collisions.c Physics step, collisions, contacts, forces, and runtime APIs. */

#include "physics_internal.h"

static void begin_provider_call(nmo_engine_t *engine, bb_physics_t *physics);
static void end_provider_call(nmo_engine_t *engine, bb_physics_t *physics);

/* ============================================================================
 * Collisions and contacts (PhysicsCollDetection, PhysicsContinuousContact)
 * ============================================================================ */

static double physics_now(const nmo_engine_t *engine)
{
    bb_physics_t *physics = bb_physics_of(engine);
    const nmo_engine_physics_provider_t *provider = bb_physics_provider_of(engine);
    if (provider == NULL || provider->time == NULL) return physics->time;
    physics->provider_callbacks++;
    double now = provider->time(provider->user_data);
    physics->provider_callbacks--;
    return now;
}

/* Whether anything listens to the entity's collisions or contacts */
static bool physics_listened(const nmo_engine_t *engine, nmo_object_id_t entity)
{
    for (size_t i = 0; i < bb_physics_of(engine)->listeners.count; i++) {
        const bb_physics_listener_t *l = &NMO_ARRAY_DATA(bb_physics_listener_t, &bb_physics_of(engine)->listeners)[i];
        if (l->alive && l->entity == entity) {
            return true;
        }
    }
    for (size_t i = 0; i < bb_physics_of(engine)->contacts.count; i++) {
        const bb_physics_contacts_t *c = &NMO_ARRAY_DATA(bb_physics_contacts_t, &bb_physics_of(engine)->contacts)[i];
        if (c->alive && c->entity == entity) {
            return true;
        }
    }
    return false;
}

/* add_listener_collision / remove_listener_collision, once per object */
static bb_contact_group_t *contact_groups(nmo_engine_t *e, bb_physics_contacts_t *contacts)
{
#ifdef NMO_COW_ENABLED
    if (!contacts->groups.value && contacts->group_count > 0 &&
        contacts->group_count <= 4) return contacts->local;
#endif
    return nmo_engine_stored_data(e, contacts->groups);
}

static void physics_listen(nmo_engine_t *engine, nmo_object_id_t entity, bool listen)
{
    const nmo_engine_physics_provider_t *provider = bb_physics_provider_of(engine);
    int32_t index = bb_physics_object_index(engine, entity);
    if (index < 0) return;
    bb_physics_object_t *object = &NMO_ARRAY_DATA(bb_physics_object_t, &bb_physics_of(engine)->objects)[index];
    if (object->listening == listen) return;
    object->listening = listen;
    if (provider != NULL && provider->listen != NULL) {
        bb_physics_t *physics = bb_physics_of(engine);
        begin_provider_call(engine, physics);
        provider->listen(provider->user_data, object->handle, listen);
        end_provider_call(engine, physics);
    }
}

static void clear_world_slot(nmo_engine_t *engine, int32_t node, size_t index)
{
    nmo_engine_block_t block = {engine, node};
    int32_t *slot = nmo_engine_block_binding(&block);
    if (slot != NULL && *slot == (int32_t)index + 1) *slot = 0;
}

static void stop_listening_if_unused(nmo_engine_t *engine, nmo_object_id_t entity)
{
    if (physics_listened(engine, entity)) return;
    bb_physics_t *physics = bb_physics_of(engine);
    int32_t index = bb_physics_object_index(engine, entity);
    if (index < 0 || NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[index].retiring) return;
    if (bb_physics_busy(physics)) physics->releases_pending = true;
    else physics_listen(engine, entity, false);
}

static void release_collision_listener(nmo_engine_t *engine, size_t index)
{
    bb_physics_listener_t *listener = &NMO_ARRAY_DATA(bb_physics_listener_t, &bb_physics_of(engine)->listeners)[index];
    clear_world_slot(engine, listener->block_node, index);
    if (!listener->alive) return;
    listener->alive = false;
    stop_listening_if_unused(engine, listener->entity);
}

/* PhysicsCollDetectionCall::Call: a listener once the target is physical */
static bool call_coll_detection(nmo_engine_t *engine, bb_physics_call_t *call)
{
    int32_t node = call->block_node;
    nmo_engine_block_t block = {engine, node};
    nmo_engine_block_t *b = &block;
    nmo_object_id_t target = nmo_engine_block_target(b);
    call->object1 = target;
    if (call->cancelled || target == 0) {
        return true;
    }
    bb_physics_t *physics = bb_physics_of(engine);
    nmo_engine_physics_collision_settings_t settings = {
        .min_speed = 0.3f, .max_speed = 0.3f, .sleep = 0.5f, .collision_id = 1,
    };
    if (physics->callbacks.read_collision_settings != NULL) {
        physics->callbacks.read_collision_settings(b, &settings);
    }
    if (call->cancelled || bb_physics_profiled_object(engine, target) < 0) {
        return call->cancelled;
    }
    bool listened = physics_listened(engine, target);
    bb_physics_listener_t *l = NULL;
#ifdef NMO_COW_ENABLED
    if (nmo_engine_has_runtime_region(engine) && !physics->listeners.capacity)
        (void)NMO_ARRAY_RESERVE(bb_physics_listener_t, &physics->listeners, 64, physics->allocator);
#endif
    if (!NMO_ARRAY_PUSH(&physics->listeners, physics->allocator, l)) {
        return true;
    }
    *l = (bb_physics_listener_t){node, target, settings.min_speed, settings.max_speed,
                                  settings.sleep, settings.collision_id, 0.0, true};
    int32_t *slot = nmo_engine_block_binding(b);
    if (slot != NULL) {
        *slot = (int32_t)physics->listeners.count;
    }
    if (!listened) {
        physics_listen(engine, target, true);
    }
    return true;
}

/* PhysicsContinuousContactCall::Call: the object's contact data, made once; done either way */
static bool call_continuous_contact(nmo_engine_t *engine, bb_physics_call_t *call)
{
    int32_t node = call->block_node;
    nmo_engine_block_t block = {engine, node};
    nmo_engine_block_t *b = &block;
    nmo_object_id_t target = nmo_engine_block_target(b);
    if (call->cancelled || target == 0) {
        return true;
    }
    bb_physics_t *physics = bb_physics_of(engine);
    nmo_engine_physics_contact_settings_t settings = {
        .delay_start = 0.1f, .delay_end = 0.1f, .group_count = 0,
    };
    if (physics->callbacks.read_contact_settings != NULL) {
        physics->callbacks.read_contact_settings(b, &settings);
    }
    if (call->cancelled || bb_physics_profiled_object(engine, target) < 0) {
        return true;
    }
    for (size_t i = 0; i < physics->contacts.count; i++) {
        if (NMO_ARRAY_DATA(bb_physics_contacts_t, &physics->contacts)[i].alive &&
            NMO_ARRAY_DATA(bb_physics_contacts_t, &physics->contacts)[i].entity == target) {
            return true; /* the object has its contact data already */
        }
    }
    int32_t count = settings.group_count;
    if (count < 0) count = 0;
    bool use_local = false;
#ifdef NMO_COW_ENABLED
    use_local = nmo_engine_has_runtime_region(engine) && count <= 4;
#endif
    bb_contact_group_t *groups = count > 0 && !use_local
        ? nmo_alloc_zeroed_array(physics->allocator, (size_t)count, sizeof(*groups), 0) : NULL;
    bool listened = physics_listened(engine, target);
    bb_physics_contacts_t *c = NULL;
    nmo_engine_stored_t handle;
    if ((count > 0 && !use_local && groups == NULL) || !nmo_engine_store(engine, groups, &handle)) {
        nmo_free(physics->allocator, groups);
        return true;
    }
    if (!NMO_ARRAY_PUSH(&physics->contacts, physics->allocator, c)) {
        nmo_engine_free_stored(engine, handle);
        return true;
    }
    *c = (bb_physics_contacts_t){node, target, settings.delay_start, settings.delay_end,
                                  handle, count, .alive = true};
    int32_t *slot = nmo_engine_block_binding(b);
    if (slot != NULL) {
        *slot = (int32_t)physics->contacts.count;
    }
    if (!listened) {
        physics_listen(engine, target, true);
    }
    return true;
}

/* The integer value of `object`'s attribute named `name`; `fallback` without one */
static int32_t attribute_named(const nmo_engine_t *engine, nmo_object_id_t object, const char *name,
                               int32_t fallback)
{
    const int32_t type = nmo_engine_find_attribute_type(engine, name);
    const void *data = NULL;
    size_t size = 0;
    if (type >= 0 && nmo_engine_object_attribute_value(engine, object, type, &data, &size, NULL) == NMO_OK &&
        data != NULL && size >= sizeof(fallback)) {
        memcpy(&fallback, data, sizeof(fallback));
    }
    return fallback;
}

/*
 * PhysicsCollDetectionListener::event_post_collision: a collision of the
 * object as fast as Min Speed, Sleep afterwards after the last and while
 * Collision is not active, with the other object of the Collision ID when
 * "Use Collision ID": the other object, the speed between Min and Max as
 * [0, 1], the normal from the object, and the world-space contact point.
 */
static bool collision_objects_live(nmo_engine_t *engine, const nmo_engine_physics_collision_t *collision)
{
    return bb_physics_live_object(engine, collision->object) >= 0 &&
           bb_physics_live_object(engine, collision->other) >= 0;
}

static void report_collision(nmo_engine_t *engine, const nmo_engine_physics_collision_t *c)
{
    bb_physics_t *physics = bb_physics_of(engine);
    if (physics == NULL || physics->resetting || c == NULL || bb_physics_live_object(engine, c->object) < 0) {
        return;
    }
    for (size_t i = 0; i < physics->listeners.count; i++) {
        bb_physics_listener_t *l = &NMO_ARRAY_DATA(bb_physics_listener_t, &physics->listeners)[i];
        if (!l->alive || l->entity != c->object) {
            continue;
        }
        nmo_engine_block_t block = {engine, l->block_node};
        nmo_engine_block_t *b = &block;
        int32_t other_id = attribute_named(engine, c->other, "Coll Detection ID", -1);
        bool use_id = physics->callbacks.collision_use_id != NULL &&
                      physics->callbacks.collision_use_id(b);
        if (use_id && other_id != l->collision_id) {
            continue;
        }
        if (bb_physics_profiled_object(engine, c->other) < 0) continue;
        double now = physics_now(engine);
        /* The clock is a provider callback and can retire an endpoint or listener. */
        if (nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN) || !collision_objects_live(engine, c) ||
            i >= physics->listeners.count) return;
        l = &NMO_ARRAY_DATA(bb_physics_listener_t, &physics->listeners)[i];
        if (!l->alive || l->entity != c->object) continue;
        if (now - l->last_time < l->sleep ||
            (physics->callbacks.collision_output_active != NULL &&
             physics->callbacks.collision_output_active(b))) {
            continue;
        }
        double magnitude = sqrt((double)c->speed[0] * c->speed[0] + (double)c->speed[1] * c->speed[1] +
                                (double)c->speed[2] * c->speed[2]);
        if (!(magnitude > l->min_speed)) {
            continue;
        }
        float scaled;
        if (magnitude < 0.0001f) {
            scaled = 0.0001f;
        } else if (l->max_speed < 0.0001f) {
            scaled = 1.0f;
        } else {
            /* The threshold uses the double length, the output division a float. */
            scaled = (float)magnitude / l->max_speed;
            if (scaled > 1.0f) scaled = 1.0f;
        }
        nmo_engine_physics_collision_report_t report = {
            .other = c->other,
            .speed = scaled,
            .position = {c->point[0], c->point[1], c->point[2]},
        };
        for (int k = 0; k < 3; k++) {
            report.normal[k] = c->object_first ? c->normal[k] : -c->normal[k];
        }
        l->last_time = now;
        if (physics->callbacks.write_collision_output != NULL) {
            physics->callbacks.write_collision_output(b, &report);
        }
    }
}

void nmo_engine_physics_collision(nmo_engine_t *engine, const nmo_engine_physics_collision_t *collision)
{
    if (engine == NULL || !nmo_engine_is(engine, NMO_ENGINE_ON_OWNER_THREAD) || nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN)) return;
    nmo_engine_enter_callback(engine);
    report_collision(engine, collision);
    nmo_engine_leave_callback(engine);
}

static void record_add(nmo_engine_t *engine, int32_t contacts, int32_t id, double time)
{
    bb_physics_t *physics = bb_physics_of(engine);
    for (size_t i = 0; i < physics->records.count; i++) {
        const bb_contact_record_t *record = &NMO_ARRAY_DATA(bb_contact_record_t, &physics->records)[i];
        if (record->contacts == contacts && record->id == id) return;
    }
    bb_contact_record_t *r = NULL;
    if (NMO_ARRAY_PUSH(&physics->records, physics->allocator, r)) {
        *r = (bb_contact_record_t){contacts, id, time};
    }
}

static void record_remove(nmo_engine_t *engine, size_t index)
{
    bb_contact_record_t *data = bb_physics_of(engine)->records.data;
    memmove(&data[index], &data[index + 1],
            (bb_physics_of(engine)->records.count - index - 1u) * sizeof(*data));
    bb_physics_of(engine)->records.count--;
}

/*
 * PhysicsContinuousContactListener (friction created / deleted): a contact
 * with an object of a "Continuous Contact ID" counts in its group; the first
 * one gives "contact on" once Time Delay Start has passed since it started,
 * the end of the last "contact off" once Time Delay End has.
 */
static void report_contact(nmo_engine_t *engine, nmo_object_id_t object, nmo_object_id_t other, bool started)
{
    bb_physics_t *physics = bb_physics_of(engine);
    if (physics == NULL || physics->resetting) {
        return;
    }
    int32_t id = attribute_named(engine, other, "Continuous Contact ID", 0) - 1;
    if (id < 0) return;
    for (size_t i = 0; i < physics->contacts.count; i++) {
        bb_physics_contacts_t *c = &NMO_ARRAY_DATA(bb_physics_contacts_t, &physics->contacts)[i];
        if (!c->alive || c->entity != object) {
            continue;
        }
        nmo_engine_block_t block = {engine, c->block_node};
        if (bb_physics_profiled_object(engine, object) < 0) return;
        if (id >= c->group_count) return;
        double now = physics_now(engine);
        /* Reading the provider clock may synchronously remove the listened
         * object and free this contact's groups. Reacquire every pointer that
         * came from the physics arrays before observing or updating it. */
        if (nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN) || i >= physics->contacts.count) return;
        c = &NMO_ARRAY_DATA(bb_physics_contacts_t, &physics->contacts)[i];
        if (!c->alive || c->entity != object || id >= c->group_count) continue;
        bb_contact_group_t *groups = contact_groups(engine, c);
        if (!groups) continue;
        bb_contact_group_t *g = groups + id;
        if (!started) {
            if (--g->number < 0) {
                g->number = 0;
            }
            if (g->number == 0 && g->active) {
                record_add(engine, (int32_t)i, id, now); /* until the end's delay passes */
            }
            continue;
        }
        if (++g->number != 1) {
            continue;
        }
        bool resumed = false;
        for (size_t r = 0; r < bb_physics_of(engine)->records.count;) {
            bb_contact_record_t *record = &NMO_ARRAY_DATA(bb_contact_record_t, &bb_physics_of(engine)->records)[r];
            if (record->contacts != (int32_t)i || record->id != id) {
                r++;
            } else if (g->active) {
                record_remove(engine, r); /* the contact goes on: no "contact off" */
            } else if (c->delay_start < now - record->time) {
                record_remove(engine, r);
                g->active = true;
                if (physics->callbacks.activate_output != NULL) {
                    physics->callbacks.activate_output(&block, 2 * id);
                }
                resumed = true;
            } else {
                r++;
            }
        }
        if (!g->active && !resumed) {
            record_add(engine, (int32_t)i, id, now);
        }
    }
}

void nmo_engine_physics_contact(nmo_engine_t *engine, nmo_object_id_t object, nmo_object_id_t other,
                                bool started)
{
    if (engine == NULL || !nmo_engine_is(engine, NMO_ENGINE_ON_OWNER_THREAD) || nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN)) return;
    nmo_engine_enter_callback(engine);
    report_contact(engine, object, other, started);
    nmo_engine_leave_callback(engine);
}

/* PhysicsContactManager::Process, after each step: the delays that passed */
static void contacts_process(nmo_engine_t *engine)
{
    bb_physics_t *physics = bb_physics_of(engine);
    double now = physics_now(engine);
    if (nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN)) return;
    for (size_t r = physics->records.count; r-- > 0;) {
        bb_contact_record_t record = NMO_ARRAY_DATA(bb_contact_record_t, &physics->records)[r];
        bb_physics_contacts_t *c = &NMO_ARRAY_DATA(bb_physics_contacts_t, &physics->contacts)[record.contacts];
        bb_contact_group_t *g = contact_groups(engine, c) + record.id;
        double elapsed = now - record.time;
        nmo_engine_block_t block = {engine, c->block_node};
        if (g->active) {
            if (g->number != 0) {
                record_remove(engine, r);
            } else if (elapsed > c->delay_end) {
                g->active = false;
                if (physics->callbacks.activate_output != NULL) {
                    physics->callbacks.activate_output(&block, 2 * record.id + 1);
                }
                record_remove(engine, r);
            }
        } else if (g->number <= 0) {
            if (c->delay_start < elapsed * 0.5) {
                record_remove(engine, r);
            }
        } else if (elapsed > c->delay_start) {
            g->active = true;
            if (physics->callbacks.activate_output != NULL) {
                physics->callbacks.activate_output(&block, 2 * record.id);
            }
            record_remove(engine, r);
        }
    }
}

/* A contact data ended: its records dropped */
static void contacts_stop(nmo_engine_t *engine, int32_t index)
{
    NMO_ARRAY_DATA(bb_physics_contacts_t, &bb_physics_of(engine)->contacts)[index].alive = false;
    for (size_t r = 0; r < bb_physics_of(engine)->records.count;) {
        if (NMO_ARRAY_DATA(bb_contact_record_t, &bb_physics_of(engine)->records)[r].contacts == index) {
            record_remove(engine, r);
        } else {
            r++;
        }
    }
}

/* PhysicsContactData's destructor ends each group that was still active. */
static void end_contact_outputs(nmo_engine_t *engine, nmo_engine_block_t *b,
                                bb_physics_contacts_t *contacts)
{
    const bb_physics_t *physics = bb_physics_of(engine);
    bb_contact_group_t *groups = contact_groups(engine, contacts);
    for (int32_t g = 0; g < contacts->group_count; g++) {
        if (groups[g].active) {
            groups[g].active = false;
            if (physics->callbacks.activate_output != NULL) {
                physics->callbacks.activate_output(b, 2 * g + 1);
            }
        }
    }
}

static void release_contacts(nmo_engine_t *engine, size_t index, bool pulse_off)
{
    bb_physics_t *physics = bb_physics_of(engine);
    bb_physics_contacts_t *contacts = &NMO_ARRAY_DATA(bb_physics_contacts_t, &physics->contacts)[index];
    clear_world_slot(engine, contacts->block_node, index);
    if (!contacts->alive) return;
    contacts_stop(engine, (int32_t)index);
    if (pulse_off) {
        nmo_engine_block_t block = {engine, contacts->block_node};
        end_contact_outputs(engine, &block, contacts);
    }
    nmo_engine_free_stored(engine, contacts->groups);
    contacts->groups = (nmo_engine_stored_t){0};
    stop_listening_if_unused(engine, contacts->entity);
}

static bool buoyancy_installed(nmo_engine_t *engine, nmo_engine_block_t *b)
{
    const bb_physics_t *physics = bb_physics_of(engine);
    const nmo_object_id_t *body = nmo_engine_block_state(b, 0);
    const bool installed = body != NULL && *body != 0;
    return physics->callbacks.is_buoyancy_installed != NULL
        ? physics->callbacks.is_buoyancy_installed(b, installed)
        : installed;
}

static void set_buoyancy_installation(nmo_engine_t *engine, nmo_engine_block_t *b,
                                      nmo_object_id_t *body, nmo_object_id_t entity)
{
    if (body != NULL) *body = entity;
    const bb_physics_t *physics = bb_physics_of(engine);
    if (physics->callbacks.set_buoyancy_installed != NULL) {
        physics->callbacks.set_buoyancy_installed(b, entity != 0);
    }
}

static void clear_buoyancy_installations(nmo_engine_t *engine, nmo_object_id_t entity)
{
    const nmo_engine_block_callback_fn callback = bb_physics_of(engine)->callbacks.buoyancy;
    if (callback == NULL) return;
    for (int32_t i = 0; i < nmo_engine_node_count(engine); i++) {
        nmo_engine_block_t block = {engine, i};
        if (nmo_engine_block_callback(&block) != callback ||
            nmo_world_class(nmo_engine_world(engine), nmo_engine_block_id(&block)) == 0) continue;
        nmo_object_id_t *body = nmo_engine_block_state(&block, 0);
        if (entity == 0 || (body != NULL && *body == entity)) {
            set_buoyancy_installation(engine, &block, body, 0);
        }
    }
}

void bb_physics_retire_physical_object(nmo_engine_t *engine, bb_physics_t *physics, nmo_object_id_t entity);

/*
 * PhysicsBuoyancyCall::Call: once the target is physical, it becomes a
 * phantom with the liquid of the plane through the three surface points in
 * it, the current flowing from the start point toward the end point at its
 * strength. A missing entity input ends the call with nothing done.
 */
static bool call_buoyancy(nmo_engine_t *engine, bb_physics_call_t *call)
{
    nmo_engine_block_t block = {engine, call->block_node};
    nmo_engine_block_t *b = &block;
    nmo_object_id_t target = nmo_engine_block_target(b);
    call->object1 = target;
    if (call->cancelled || target == 0 || buoyancy_installed(engine, b)) {
        return true;
    }
    bb_physics_t *physics = bb_physics_of(engine);
    nmo_engine_physics_buoyancy_inputs_t inputs = {0};
    if (physics->callbacks.read_buoyancy_inputs == NULL ||
        !physics->callbacks.read_buoyancy_inputs(b, &inputs)) {
        return true;
    }
    if (call->cancelled) {
        return true;
    }
    nmo_vector_t points[5];
    for (int i = 0; i < 5; i++) {
        nmo_matrix_t world;
        if (!bb_physics_world_of(engine, inputs.points[i], &world)) {
            return true;
        }
        points[i] = bb_physics_row(&world, 3);
    }
    nmo_engine_physics_buoyancy_t buoyancy;
    memset(&buoyancy, 0, sizeof(buoyancy));
    buoyancy.object = target;
    for (int i = 0; i < 3; i++) {
        bb_physics_set3(buoyancy.surface[i], points[i]);
    }
    const float *p0 = buoyancy.surface[0], *p1 = buoyancy.surface[1], *p2 = buoyancy.surface[2];
    nmo_vector_t a = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
    nmo_vector_t c = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
    nmo_vector_t normal = nmo_vector_cross(&a, &c);
    if (normal.x * normal.x + normal.y * normal.y + normal.z * normal.z <= 0.0001f) return false;
    nmo_vector_t start = points[3];
    nmo_vector_t end = points[4];
    float d[3] = {end.x - start.x, end.y - start.y, end.z - start.z};
    float speed_squared = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    if (speed_squared > 0.0001f) {
        /* The threshold is a float calculation. IVP's fast_normize widens
         * the squares independently, then stores the unit vector before mult. */
        double x = d[0], y = d[1], z = d[2];
        double length = sqrt(x * x + y * y + z * z);
        for (int k = 0; k < 3; k++) {
            float unit = (float)(d[k] / length);
            buoyancy.current[k] = unit * inputs.strength;
        }
    }
    buoyancy.density = inputs.density;
    buoyancy.damp_factor = inputs.damp_factor;
    buoyancy.friction_factor = inputs.friction_factor;
    buoyancy.viscosity = inputs.viscosity;
    buoyancy.torque_factor = inputs.torque_factor;
    buoyancy.suction_factor = inputs.suction_factor;
    int32_t index = bb_physics_profiled_object(engine, target);
    if (index < 0) {
        return false;
    }
    nmo_object_id_t *body = nmo_engine_block_state(b, sizeof(*body));
    if (body == NULL) return true;
    void *handle = NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[index].handle;
    const nmo_engine_physics_provider_t *provider = bb_physics_provider_of(engine);
    nmo_status_t status = provider != NULL && provider->add_buoyancy != NULL
        ? provider->add_buoyancy(provider->user_data, handle, &buoyancy)
        : NMO_OK;
    if (status == NMO_OK && !call->cancelled) {
        set_buoyancy_installation(engine, b, body, target);
    } else if (status == NMO_ERR_CORRUPT && !nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN)) {
        int32_t current = bb_physics_live_object(engine, target);
        if (current >= 0 && NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[current].handle == handle) {
            bb_physics_retire_physical_object(engine, physics, target);
        }
    }
    return true;
}

/* Preserve first-match order, including duplicate entities during callback
 * reentry. Rebuild before any callback that can inspect a compacted array. */
static void index_body(bb_physics_t *physics, size_t i)
{
    if (i >= 128) return;
    const bb_physics_object_t *objects = NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects);
    uint8_t bucket = (uint8_t)objects[i].desc.entity;
    while (physics->body_index[bucket]) ++bucket;
    physics->body_index[bucket] = (uint8_t)(i + 1);
}

static void rebuild_body_index(bb_physics_t *physics)
{
    memset(physics->body_index, 0, sizeof(physics->body_index));
    for (size_t i = 0; i < physics->objects.count && i < 128; ++i) index_body(physics, i);
}

static void release_physical_object(nmo_engine_t *engine, bb_physics_t *physics, size_t index,
                                    const nmo_engine_physics_provider_t *provider)
{
    bb_physics_object_t *record = &NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[index];
    bb_physics_object_t object = *record;
    physics->objects.count--;
    memmove(record, record + 1, (physics->objects.count - index) * sizeof(*record));
    /* The transfer visitor also covers dormant capacity. A retired proxy
     * must not survive in the last row after the live prefix moves. */
    NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[physics->objects.count].handle = NULL;
    if (index < 128) rebuild_body_index(physics);
    if (provider != NULL && object.listening && provider->listen != NULL) {
        provider->listen(provider->user_data, object.handle, false);
    }
    if (provider != NULL && provider->destroy_object != NULL) {
        provider->destroy_object(provider->user_data, object.handle);
    }
    bb_physics_free_object(engine, &object);
}

static void finish_resource_releases(nmo_engine_t *engine, bb_physics_t *physics)
{
    if (!physics->releases_pending || bb_physics_busy(physics)) return;
    physics->releasing = true;
    while (physics->releases_pending) {
        physics->releases_pending = false;
        for (size_t i = 0; i < physics->constraints.count; i++) {
            if (NMO_ARRAY_DATA(bb_physics_constraint_t, &physics->constraints)[i].release_pending) {
                bb_physics_release_constraint(&NMO_ARRAY_DATA(bb_physics_constraint_t, &physics->constraints)[i], bb_physics_provider_of(engine));
            }
        }
        /* A release callback can retire another body and its constraints. */
        for (size_t i = 0; i < physics->objects.count && !physics->releases_pending;) {
            const bb_physics_object_t *object = &NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[i];
            if (object->retiring) {
                release_physical_object(engine, physics, i, bb_physics_provider_of(engine));
            } else {
                if (object->listening && !physics_listened(engine, object->desc.entity)) {
                    physics_listen(engine, object->desc.entity, false);
                }
                i++;
            }
        }
    }
    physics->releasing = false;
}

/* A Behavior can change its bindings without replacing the installed handle. */
static bool physics_binding_matches(nmo_engine_t *engine, bb_physics_t *physics, int32_t node,
                                    nmo_object_id_t entity, bool joint)
{
    nmo_engine_block_t block = {engine, node};
    if (nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN) || !nmo_world_has(nmo_engine_world(engine), nmo_engine_block_id(&block))) {
        return false;
    }
    return nmo_engine_block_target(&block) == entity ||
           (joint && !nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN) &&
            physics->callbacks.read_second_object != NULL &&
            physics->callbacks.read_second_object(&block) == entity);
}

static void retire_physical_bindings(nmo_engine_t *engine, bb_physics_t *physics, nmo_object_id_t entity)
{
    /* Demanding a binding can run a parameter operation. Keep provider
     * handles and queue entries valid while that operation calls back. */
    physics->inspecting_calls++;
    bb_physics_cancel_calls_on(engine, physics, entity);
    const size_t constraints = physics->constraints.count;
    const size_t listeners = physics->listeners.count;
    const size_t contacts = physics->contacts.count;
    for (size_t i = 0; i < constraints; i++) {
        const bb_physics_constraint_t record = NMO_ARRAY_DATA(bb_physics_constraint_t, &physics->constraints)[i];
        if (!record.alive || record.release_pending) continue;
        if (record.desc.object1 == entity || record.desc.object2 == entity ||
            physics_binding_matches(engine, physics, record.block_node, entity,
                                    record.desc.kind != NMO_ENGINE_PHYSICS_FORCE)) {
            clear_world_slot(engine, record.block_node, i);
            NMO_ARRAY_DATA(bb_physics_constraint_t, &physics->constraints)[i].release_pending = true;
        }
    }
    for (size_t i = 0; i < listeners; i++) {
        const bb_physics_listener_t listener = NMO_ARRAY_DATA(bb_physics_listener_t, &physics->listeners)[i];
        if (listener.alive &&
            (listener.entity == entity ||
             physics_binding_matches(engine, physics, listener.block_node, entity, false))) {
            release_collision_listener(engine, i);
        }
    }
    for (size_t i = 0; i < contacts; i++) {
        const bb_physics_contacts_t contact = NMO_ARRAY_DATA(bb_physics_contacts_t, &physics->contacts)[i];
        if (!contact.alive) continue;
        const bool current_binding =
            physics_binding_matches(engine, physics, contact.block_node, entity, false);
        if (contact.entity == entity || current_binding) {
            if (current_binding) {
                (void)bb_physics_profiled_object(engine, entity);
            }
            release_contacts(engine, i, true);
        }
    }
    physics->inspecting_calls--;
    bb_physics_discard_calls(engine, physics);
}

void bb_physics_retire_physical_object(nmo_engine_t *engine, bb_physics_t *physics, nmo_object_id_t entity)
{
    if (physics->resetting) return;
    int32_t index = bb_physics_object_index(engine, entity);
    if (index < 0 || NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[index].retiring) return;
    /* Direct SDK removals can run between frames. Keep the engine alive
       through provider callbacks and the release of their backing storage. */
    nmo_engine_enter_callback(engine);
    NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[index].retiring = true;
    physics->releases_pending = true;
    retire_physical_bindings(engine, physics, entity);
    clear_buoyancy_installations(engine, entity);
    finish_resource_releases(engine, physics);
    nmo_engine_leave_callback(engine);
}

/* OnCKPostReset closes the world. The Reset blocks additionally clear the
 * smoothed time and reopen the world before the next simulation. */
void bb_physics_reset_world(nmo_engine_t *engine, bb_physics_world_reset_t mode)
{
    bb_physics_t *physics = bb_physics_of(engine);
    if (physics->resetting) return;
    if (bb_physics_busy(physics)) {
        if (mode > physics->reset_requested) physics->reset_requested = mode;
        return;
    }
    physics->reset_requested = BB_PHYSICS_WORLD_RESET_NONE;
    const bool reopen = mode == BB_PHYSICS_WORLD_RESET_REOPEN;
    if (!reopen && !physics->world_open) return; /* startup or a repeated Context reset */
    nmo_engine_enter_callback(engine);
    physics->resetting = true;
    physics->releases_pending = false;
    physics->world_open = false;
    const nmo_engine_physics_provider_t *provider = bb_physics_provider_of(engine);
    const nmo_engine_physics_world_lifecycle_t lifecycle = physics->provider.lifecycle;
    bb_physics_clear_calls(engine, physics, 0);
    clear_buoyancy_installations(engine, 0);
    for (size_t i = 0; i < physics->constraints.count; i++) {
        clear_world_slot(engine, NMO_ARRAY_DATA(bb_physics_constraint_t, &physics->constraints)[i].block_node, i);
    }
    for (size_t i = 0; i < physics->listeners.count; i++) {
        clear_world_slot(engine, NMO_ARRAY_DATA(bb_physics_listener_t, &physics->listeners)[i].block_node, i);
    }
    if (provider != NULL && provider->listen != NULL) {
        for (size_t i = 0; i < physics->objects.count; i++) {
            const bb_physics_object_t *object = &NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[i];
            if (object->listening) {
                provider->listen(provider->user_data, object->handle, false);
            }
        }
    }
    for (size_t i = 0; i < physics->contacts.count; i++) {
        bb_physics_contacts_t *contacts = &NMO_ARRAY_DATA(bb_physics_contacts_t, &physics->contacts)[i];
        clear_world_slot(engine, contacts->block_node, i);
        nmo_engine_block_t block = {engine, contacts->block_node};
        if (contacts->alive && nmo_world_has(nmo_engine_world(engine), nmo_engine_block_id(&block))) {
            nmo_object_id_t target = nmo_engine_block_target(&block);
            if (target != 0) (void)bb_physics_profiled_object(engine, target);
            end_contact_outputs(engine, &block, contacts);
        }
        nmo_engine_free_stored(engine, contacts->groups);
    }
    physics->listeners.count = 0;
    physics->contacts.count = 0;
    physics->records.count = 0;
    if (provider != NULL) {
        if (lifecycle.close_world != NULL) {
            lifecycle.close_world(provider->user_data);
        } else if (provider->reset != NULL) {
            if (reopen) provider->reset(provider->user_data);
            else physics->legacy_reset_on_play = true;
        }
    }
    for (size_t i = 0; i < physics->constraints.count; i++) {
        bb_physics_release_constraint(&NMO_ARRAY_DATA(bb_physics_constraint_t, &physics->constraints)[i], provider);
    }
    physics->constraints.count = 0;
    for (size_t i = 0; i < physics->objects.count; i++) {
        bb_physics_object_t *object = &NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[i];
        if (provider != NULL && provider->destroy_object != NULL) {
            provider->destroy_object(provider->user_data, object->handle);
        }
        bb_physics_free_object(engine, object);
    }
    physics->objects.count = 0;
    rebuild_body_index(physics);
    bb_physics_clear_collision_surfaces(engine, physics, provider);
    bb_physics_init(engine);
    physics->time = 0.0;
    if (reopen && !nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN)) {
        physics->delta = 0.0f;
        physics->physics_delta = 0.0f;
        physics->world_open = true;
        if (lifecycle.open_world != NULL) lifecycle.open_world(provider->user_data);
    }
    if (!nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN) && mode != BB_PHYSICS_WORLD_RESET_RETIRE &&
        provider != NULL && lifecycle.open_world == NULL &&
        provider->reset == NULL && provider->set_gravity != NULL) {
        provider->set_gravity(provider->user_data, physics->gravity);
    }
    physics->resetting = false;
    /* A host can request Play while its Context reset is still deferred. */
    if (mode == BB_PHYSICS_WORLD_RESET_CLOSE && nmo_engine_is(engine, NMO_ENGINE_PLAYING) && !nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN)) {
        bb_physics_manager_play(engine, physics);
    }
    nmo_engine_leave_callback(engine);
}

static bool call_run(nmo_engine_t *engine, bb_physics_call_t *call)
{
    switch (call->kind) {
    case NMO_ENGINE_PHYSICS_REQUEST_BUOYANCY: return call_buoyancy(engine, call);
    case NMO_ENGINE_PHYSICS_REQUEST_WAKE_UP: return bb_physics_call_wake_up(engine, call->block_node);
    case NMO_ENGINE_PHYSICS_REQUEST_COLL_DETECTION: return call_coll_detection(engine, call);
    case NMO_ENGINE_PHYSICS_REQUEST_CONTINUOUS_CONTACT: return call_continuous_contact(engine, call);
    case NMO_ENGINE_PHYSICS_REQUEST_DELETE_SURFACES: return bb_physics_call_delete_surfaces(engine);
    default:
        return bb_physics_call_constraint(engine, call, (nmo_engine_physics_constraint_kind_t)call->kind);
    }
}

/* A call stays out of both queues while its provider code runs. A callback
 * can cancel it or clear either queue, and only this invocation may free it. */
static bool run_pending_call(nmo_engine_t *engine, bb_physics_call_t *call)
{
    if (!nmo_world_has(nmo_engine_world(engine), call->behavior)) return false;
    bb_physics_t *physics = bb_physics_of(engine);
    bb_physics_active_t active = {call, physics->active_call};
    physics->active_call = &active;
    bool done = call_run(engine, call);
    physics->active_call = active.previous;
    return !done && !call->cancelled && !nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN) &&
           nmo_world_has(nmo_engine_world(engine), call->behavior);
}

/* All current Physics_RT requests use the pre-simulation type-2 queue. */
static void physics_call(nmo_engine_block_t *b, int kind)
{
    nmo_engine_t *engine = nmo_engine_block_engine(b);
    bb_physics_t *physics = bb_physics_of(engine);
    bb_physics_call_t call = {.kind = kind, .block_node = nmo_engine_block_node(b), .behavior = nmo_engine_block_id(b)};
    bb_physics_clear_calls(engine, physics, call.behavior);
    const bool retry = run_pending_call(engine, &call);
    finish_resource_releases(engine, physics);
    if (!retry) return;

    bb_physics_call_t *kept = nmo_alloc(physics->allocator, sizeof(*kept), 0);
    if (kept == NULL) return;
    nmo_engine_stored_t handle;
    if (!nmo_engine_store(engine, kept, &handle)) {
        nmo_free(physics->allocator, kept);
        return;
    }
    *kept = call;
    kept->next = physics->calls.head;
    physics->calls.head = handle;
    if (!physics->calls.tail.value) physics->calls.tail = handle;
}

static void retry_physics_calls(nmo_engine_t *engine, bb_physics_t *physics)
{
    physics->call_batch = physics->calls;
    physics->calls = (bb_physics_calls_t){0};
    while (physics->call_batch.head.value && !nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN)) {
        nmo_engine_stored_t current = physics->call_batch.head;
        bb_physics_call_t *call = nmo_engine_stored_data(engine, current);
        physics->call_batch.head = call->next;
        if (!physics->call_batch.head.value) physics->call_batch.tail = (nmo_engine_stored_t){0};
        const bool retry = run_pending_call(engine, call);
        if (!nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN)) {
            finish_resource_releases(engine, physics);
        }
        if (!retry) {
            nmo_engine_free_stored(engine, current);
            continue;
        }
        /* Keep retrying in the same order, behind any newly queued calls. */
        call->next = (nmo_engine_stored_t){0};
        bb_physics_call_t *tail = nmo_engine_stored_data(engine, physics->calls.tail);
        if (tail) tail->next = current;
        else physics->calls.head = current;
        physics->calls.tail = current;
    }
}

static bool process_pending_world_reset(nmo_engine_t *engine, bb_physics_t *physics)
{
    if (physics->reset_requested == BB_PHYSICS_WORLD_RESET_NONE) return false;
    bb_physics_reset_world(engine, physics->reset_requested);
    return true;
}

static bool finish_physics_mutations(nmo_engine_t *engine, bb_physics_t *physics)
{
    if (nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN) || process_pending_world_reset(engine, physics)) return true;
    finish_resource_releases(engine, physics);
    return nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN) || process_pending_world_reset(engine, physics);
}

/* Direct SDK calls also run between frames. Keep the world pinned across all
 * hooks of one operation and drain deferred work before allowing another step. */
static void begin_provider_call(nmo_engine_t *engine, bb_physics_t *physics)
{
    nmo_engine_enter_callback(engine);
    ++physics->provider_callbacks;
}

static void end_provider_call(nmo_engine_t *engine, bb_physics_t *physics)
{
    --physics->provider_callbacks;
    if (!physics->resetting && !bb_physics_busy(physics)) {
        (void)finish_physics_mutations(engine, physics);
    }
    nmo_engine_leave_callback(engine);
}

static bool known_core_center(const bb_physics_object_t *object)
{
    return !object->desc.automatic_mass_center || object->desc.shape == NMO_ENGINE_PHYSICS_BALL;
}

static void remember_fallback_pose(bb_physics_object_t *object, const nmo_matrix_t *pose,
                                   uint64_t frame)
{
    object->fallback_pose = *pose;
    object->fallback_pose_frame = frame;
    object->has_fallback_pose = true;
}

/* FillTemplateInfo converts the transposed entity basis to a float
 * quaternion. The core's resulting rigid basis is used at creation. */
static void remember_initial_fallback_pose(bb_physics_object_t *object,
                                           const nmo_matrix_t *entity_pose, uint64_t frame)
{
    nmo_matrix_t transposed = *entity_pose;
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) transposed.m[r][c] = entity_pose->m[c][r];
    }
    nmo_quaternion_t q;
    float rows[3][3], components[4];
    for (int r = 0; r < 3; r++) memcpy(rows[r], transposed.m[r], sizeof(rows[r]));
    nmo_quaternion_from_rotation_rows((const float (*)[3])rows, components);
    q = (nmo_quaternion_t){components[0], components[1], components[2], components[3]};
    nmo_matrix_t rotation;
    if (!nmo_engine_rotation_matrix(&q, &rotation)) return;

    nmo_matrix_t pose = *entity_pose;
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) pose.m[r][c] = rotation.m[c][r];
    }
    remember_fallback_pose(object, &pose, frame);
}

static void remember_simulated_pose(void *user, nmo_object_id_t entity, const nmo_matrix_t *matrix)
{
    nmo_engine_t *engine = user;
    const int32_t index = bb_physics_live_object(engine, entity);
    if (index < 0) return;
    bb_physics_object_t *object = &NMO_ARRAY_DATA(bb_physics_object_t, &bb_physics_of(engine)->objects)[index];
    if (!known_core_center(object)) return;
    remember_fallback_pose(object, matrix, nmo_engine_frame(engine) + 1u);
}

/*
 * CKIpionManager::PostProcess: the frame time smoothed (a quarter of the
 * new one, three of the last), the kept calls tried again, then a step.
 */
void bb_physics_step(nmo_engine_t *engine)
{
    bb_physics_t *physics = bb_physics_of(engine);
    if (bb_physics_busy(physics)) return;
    if (finish_physics_mutations(engine, physics)) return;
    if (!physics->world_open) return;
    /* NeMo2 rounds both stores independently from the same VxScalar intermediate. */
    nmo_engine_block_t any_block = {engine, 0};
    const double smoothed = (nmo_engine_block_delta_time(&any_block) + physics->delta * 3.0) * 0.25;
    physics->delta = (float)smoothed;
    physics->physics_delta = (float)(smoothed * physics->time_factor);
    retry_physics_calls(engine, physics);
    if (finish_physics_mutations(engine, physics)) return;
    const nmo_engine_physics_provider_t *provider = bb_physics_provider_of(engine);
    const nmo_engine_physics_provider_extensions_t *ext = &physics->provider.extensions;
    const bool simulates = provider != NULL && provider->simulate != NULL;
    const bool separate_publication = simulates && ext->publish_poses != NULL;
    const bool watch = simulates && (provider->push != NULL || ext->push_world_f64 != NULL) &&
                       ext->push_core == NULL && ext->apply_impulse == NULL;
    const nmo_engine_pose_observer_t observer = {.write = remember_simulated_pose, .user = engine};
    nmo_engine_pose_observer_t previous = {0};
    if (simulates) {
        if (watch && !separate_publication) previous = nmo_engine_swap_pose_observer(engine, observer);
        physics->simulating = true;
        provider->simulate(provider->user_data, engine, physics->physics_delta);
        physics->simulating = false;
        if (watch && !separate_publication) nmo_engine_swap_pose_observer(engine, previous);
        if (finish_physics_mutations(engine, physics)) return;
    }
    physics->time += physics->physics_delta;
    contacts_process(engine);
    if (separate_publication && !finish_physics_mutations(engine, physics)) {
        if (watch) previous = nmo_engine_swap_pose_observer(engine, observer);
        physics->simulating = true;
        ext->publish_poses(provider->user_data, engine);
        physics->simulating = false;
        if (watch) nmo_engine_swap_pose_observer(engine, previous);
        (void)finish_physics_mutations(engine, physics);
    }
}

static const nmo_mesh_state_t *mesh_state(nmo_engine_t *engine, nmo_object_id_t id)
{
    return id != 0 ? nmo_world_get(nmo_engine_world(engine), id, NMO_CID_MESH) : NULL;
}

#define PHYSICS_COLLISION_GROUP_CAPACITY 8 /* Including the string terminator in IVP. */

bool nmo_engine_physics_can_physicalize(nmo_engine_t *engine, nmo_object_id_t entity)
{
    nmo_matrix_t world;
    return engine != NULL && bb_physics_world_of(engine, entity, &world);
}

bool nmo_engine_physics_profile_body_change(nmo_engine_t *engine, nmo_object_id_t entity, bool creating)
{
    bb_physics_t *physics = bb_physics_of(engine);
    if (creating) physics->physicalize_calls++;
    else physics->dephysicalize_calls++;
    return bb_physics_profiled_object(engine, entity) >= 0;
}

void nmo_engine_physics_remove_body(nmo_engine_t *engine, nmo_object_id_t entity)
{
    bb_physics_retire_physical_object(engine, bb_physics_of(engine), entity);
}

static int install_body(nmo_engine_t *engine, nmo_engine_physics_object_t desc,
                        const nmo_engine_physics_shapes_t *shapes)
{
    bb_physics_t *physics = bb_physics_of(engine);
    const nmo_engine_physics_provider_t *provider = bb_physics_provider_of(engine);
    /* The block checked liveness before reading its inputs. Keep using the
     * entity's transform slot if active evaluation removed it in the meantime. */
    nmo_matrix_t entity_world, entity_local;
    if (!nmo_engine_entity_last_matrices(engine, desc.entity, &entity_world, &entity_local)) {
        return NMO_ENGINE_BR_OWNERERROR;
    }
    const int32_t convex = shapes->convex_count, balls = shapes->ball_count,
                  concave = shapes->concave_count;
    const char *group = desc.collision_group != NULL ? desc.collision_group : "";
    const char *surface = desc.collision_surface != NULL ? desc.collision_surface : "";
    nmo_object_id_t *local_meshes = NULL;
    nmo_engine_physics_ball_t *local_sphere = NULL;
    const bool new_surface = surface[0] != '\0' && balls <= 0 && !bb_physics_has_surface(engine, surface);
#ifdef NMO_COW_ENABLED
    /* A body outside the slots allocates, and its world can no longer be handed to
     * another worker. A full name table only matters to a surface it has not seen. */
    bb_shape_slot_t *slot = NULL;
    if (nmo_engine_has_runtime_region(engine) && balls <= 1 && convex <= 4 && concave <= 4 - convex &&
        strlen(surface) < sizeof(physics->shape_slots[0].surface) &&
        strlen(group) < sizeof(physics->shape_slots[0].group) &&
        (!new_surface || physics->cached_count < BB_PHYSICS_SURFACE_NAMES)) {
        for (size_t i = 0; i < BB_PHYSICS_SHAPE_SLOTS; ++i) {
            if (physics->shape_slots[i].used) continue;
            slot = &physics->shape_slots[i];
            memset(slot, 0, sizeof(*slot));
            local_meshes = slot->meshes;
            if (balls) local_sphere = &slot->sphere;
            break;
        }
    }
#endif
    nmo_object_id_t *meshes = local_meshes ? local_meshes :
        nmo_alloc_zeroed_array(physics->allocator, (size_t)convex + (size_t)concave + 1u,
                               sizeof(*meshes), 0);
    nmo_engine_physics_ball_t *spheres = local_sphere ? local_sphere : balls > 0
        ? nmo_alloc_zeroed_array(physics->allocator, (size_t)balls, sizeof(*spheres), 0) : NULL;
    if (meshes == NULL || (balls > 0 && spheres == NULL)) {
        if (!local_meshes) nmo_free(physics->allocator, meshes);
        if (!local_sphere) nmo_free(physics->allocator, spheres);
        return NMO_ENGINE_BR_GENERICERROR;
    }
    if (convex > 0) {
        memcpy(meshes, shapes->convex, (size_t)convex * sizeof(*meshes));
    }
    if (balls > 0) {
        memcpy(spheres, shapes->balls, (size_t)balls * sizeof(*spheres));
    }
    desc.ball_radius = balls > 0 ? spheres[0].radius : 1.0f;
    if (concave > 0) {
        memcpy(meshes + convex, shapes->concave, (size_t)concave * sizeof(*meshes));
    }
    for (int i = 0; i < 3; i++) {
        const nmo_vector_t axis = bb_physics_row(&entity_local, i);
        desc.scale[i] = nmo_vector_magnitude(&axis);
    }

    /* CreatePhysicsObjectOnParameters */
    if (strlen(group) >= PHYSICS_COLLISION_GROUP_CAPACITY) {
        if (!local_meshes) nmo_free(physics->allocator, meshes);
        if (!local_sphere) nmo_free(physics->allocator, spheres);
        return -1; /* CKERR_INVALIDPARAMETER */
    }
    bool valid_shape = true;
    bool remember_surface = false;
    if (surface[0] == '\0' || balls > 0) {
        bool offset = balls == 1 && !(fabsf(spheres[0].center[0]) <= 0.0001f &&
                                      fabsf(spheres[0].center[1]) <= 0.0001f &&
                                      fabsf(spheres[0].center[2]) <= 0.0001f);
        desc.shape = balls > 1 || offset ? NMO_ENGINE_PHYSICS_COMPOUND_BALLS : NMO_ENGINE_PHYSICS_BALL;
        if (surface[0] == '\0') {
            desc.enable_collision = false;
        }
    } else {
        desc.shape = NMO_ENGINE_PHYSICS_POLYGON;
        if (new_surface) {
            int32_t valid_meshes = 0;
            for (int32_t i = 0; i < convex; i++) {
                const nmo_mesh_state_t *mesh = mesh_state(engine, meshes[i]);
                valid_meshes += mesh != NULL && mesh->vertex_count > 0 ? 1 : 0;
            }
            for (int32_t i = 0; i < concave; i++) {
                valid_meshes += meshes[convex + i] != 0 ? 1 : 0;
            }
            valid_shape = valid_meshes > 0;
            remember_surface = valid_shape;
        }
    }
    bb_physics_object_t *object = NULL;
#ifdef NMO_COW_ENABLED
    /* Keep the ordered body prefix stable across bursts of Physicalize.
     * Only pay for a larger slab once a world has many active objects. */
    if (valid_shape && nmo_engine_has_runtime_region(engine) && physics->objects.count == 32 &&
        physics->objects.capacity == physics->objects.count)
        (void)NMO_ARRAY_RESERVE(bb_physics_object_t, &physics->objects, 128, physics->allocator);
#endif
    if (!valid_shape || !NMO_ARRAY_PUSH(&physics->objects, physics->allocator, object)) {
        if (!local_meshes) nmo_free(physics->allocator, meshes);
        if (!local_sphere) nmo_free(physics->allocator, spheres);
        return valid_shape ? NMO_ENGINE_BR_GENERICERROR : -1; /* CKERR_INVALIDPARAMETER */
    }
    memset(object, 0, sizeof(*object));
    object->ball_count = balls;
    char *surface_copy, *group_copy;
    nmo_engine_stored_t cached = {0};
#ifdef NMO_COW_ENABLED
    if (slot) {
        slot->used = true;
        object->shape_slot = (uint32_t)(slot - physics->shape_slots) + 1u;
        memcpy(slot->surface, surface, strlen(surface) + 1);
        memcpy(slot->group, group, strlen(group) + 1);
        surface_copy = slot->surface;
        group_copy = slot->group;
    } else
#endif
    {
        surface_copy = nmo_strdup(physics->allocator, surface);
        group_copy = nmo_strdup(physics->allocator, group);
        char *cache_name = remember_surface ? nmo_strdup(physics->allocator, surface) : NULL;
        if (!surface_copy || !group_copy ||
            (remember_surface && (!cache_name ||
                !NMO_ARRAY_RESERVE(nmo_engine_stored_t, &physics->surfaces, physics->surfaces.count + 1u,
                                   physics->allocator))) ||
            !nmo_engine_store(engine, meshes, &object->meshes) ||
            !nmo_engine_store(engine, spheres, &object->balls) ||
            !nmo_engine_store(engine, surface_copy, &object->surface) ||
            !nmo_engine_store(engine, group_copy, &object->group) ||
            !nmo_engine_store(engine, cache_name, &cached)) {
            if (!object->meshes.value) nmo_free(physics->allocator, meshes);
            if (!object->balls.value) nmo_free(physics->allocator, spheres);
            if (!object->surface.value) nmo_free(physics->allocator, surface_copy);
            if (!object->group.value) nmo_free(physics->allocator, group_copy);
            nmo_free(physics->allocator, cache_name);
            bb_physics_free_object(engine, object);
            physics->objects.count--;
            return NMO_ENGINE_BR_GENERICERROR;
        }
    }
    desc.convex_count = convex;
    desc.concave_count = concave;
    object->desc = desc;
    index_body(physics, physics->objects.count - 1);
    object->desc.convex = object->desc.concave = NULL;
    object->desc.collision_surface = object->desc.collision_group = NULL;
    desc.convex = meshes;
    desc.concave = meshes + convex;
    desc.collision_surface = surface_copy;
    desc.collision_group = group_copy;
    if (provider != NULL && provider->create_object != NULL) {
        const nmo_engine_physics_provider_extensions_t *ext = &bb_physics_of(engine)->provider.extensions;
        if (desc.start_frozen && ext->push_world_f64 != NULL && ext->push_core == NULL &&
            ext->apply_impulse == NULL && known_core_center(object)) {
            /* Physicalize samples the entity before any subsequent scene edits.
             * WakeUp only queues a revival before this frame's simulation. */
            remember_initial_fallback_pose(object, &entity_world, nmo_engine_frame(engine));
        }
        nmo_status_t status = provider->create_object(provider->user_data, &desc, &object->handle);
        if (status != NMO_OK) {
            if (object->handle != NULL && provider->destroy_object != NULL) {
                provider->destroy_object(provider->user_data, object->handle);
            }
            nmo_engine_free_stored(engine, cached);
            bb_physics_free_object(engine, object);
            bb_physics_of(engine)->objects.count--;
            rebuild_body_index(physics);
            return -1; /* CKERR_INVALIDPARAMETER */
        }
    }
#ifdef NMO_COW_ENABLED
    if (slot && remember_surface && physics->cached_count < BB_PHYSICS_SURFACE_NAMES)
        memcpy(physics->cached_names[physics->cached_count++], slot->surface, sizeof(slot->surface));
#endif
    if (cached.value) NMO_ARRAY_DATA(nmo_engine_stored_t, &physics->surfaces)[physics->surfaces.count++] = cached;
    return NMO_ENGINE_BR_OK;
}

int nmo_engine_physics_create_body(nmo_engine_t *engine, nmo_engine_physics_object_t desc,
    const nmo_engine_physics_shapes_t *shapes)
{
    if (engine == NULL || shapes == NULL || shapes->convex_count < 0 ||
        shapes->ball_count < 0 || shapes->concave_count < 0 ||
        (shapes->convex_count > 0 && shapes->convex == NULL) ||
        (shapes->ball_count > 0 && shapes->balls == NULL) ||
        (shapes->concave_count > 0 && shapes->concave == NULL)) {
        return NMO_ENGINE_BR_GENERICERROR;
    }
    bb_physics_t *physics = bb_physics_of(engine);
    /* The provider writes into the new row. Until installation or rollback is
       complete it must not be relocated, released or captured in a snapshot. */
    if (physics->provider_callbacks || physics->releasing || physics->resetting) {
        return NMO_ENGINE_BR_GENERICERROR;
    }
    begin_provider_call(engine, physics);
    int result = install_body(engine, desc, shapes);
    end_provider_call(engine, physics);
    return result;
}

/* Physicalize's explicit center is an unscaled object-space offset. The
 * automatic center of a centered sphere is its origin. */
static void known_core_point_world(const nmo_matrix_t *pose, nmo_vector_t point,
                                    const float center[3], double world[3])
{
    nmo_vector_t axes[3];
    for (int i = 0; i < 3; i++) {
        axes[i] = (nmo_vector_t){pose->m[i][0], pose->m[i][1], pose->m[i][2]};
        nmo_vector_normalize(&axes[i]);
    }
    const double x = (double)point.x + center[0];
    const double y = (double)point.y + center[1];
    const double z = (double)point.z + center[2];
    world[0] = pose->m[3][0] + x * axes[0].x + y * axes[1].x + z * axes[2].x;
    world[1] = pose->m[3][1] + x * axes[0].y + y * axes[1].y + z * axes[2].y;
    world[2] = pose->m[3][2] + x * axes[0].z + y * axes[1].z + z * axes[2].z;
}

static bool core_pose_point_world(const nmo_engine_physics_provider_t *provider,
                                  const nmo_engine_physics_provider_extensions_t *ext, void *handle,
                                  const float point[3], double at[3])
{
    if (ext->read_core_pose == NULL) return false;
    nmo_engine_physics_core_pose_t pose = {
        .center_of_mass = {NAN, NAN, NAN},
        .axes = {{NAN, NAN, NAN}, {NAN, NAN, NAN}, {NAN, NAN, NAN}},
    };
    if (!ext->read_core_pose(provider->user_data, handle, &pose)) return false;
    double world[3];
    for (int i = 0; i < 3; i++) {
        world[i] = (point[0] * pose.axes[0][i] + point[1] * pose.axes[1][i] +
                    point[2] * pose.axes[2][i]) + pose.center_of_mass[i];
        if (!isfinite(world[i])) return false;
    }
    memcpy(at, world, sizeof(world));
    return true;
}

static bool impulse_world_active(const nmo_engine_t *engine)
{
    return !nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN) &&
           bb_physics_of(engine)->reset_requested == BB_PHYSICS_WORLD_RESET_NONE;
}

static void push_world_impulse(nmo_engine_t *engine, const nmo_engine_physics_provider_t *provider,
                               void *handle, const nmo_vector_t *core_point, double at[3],
                               const float impulse[3])
{
    bb_physics_t *physics = bb_physics_of(engine);
    const nmo_engine_physics_provider_extensions_t *ext = &physics->provider.extensions;
    const bool wide = ext->push_world_f64 != NULL;
    if (!wide && provider->push == NULL) return;

    if (core_point != NULL) {
        bool resolved = false;
        float point[3];
        bb_physics_set3(point, *core_point);
        if (wide && ext->core_point_to_world_f64 != NULL) {
            double reported[3] = {NAN, NAN, NAN};
            resolved = ext->core_point_to_world_f64(provider->user_data, handle, point, reported) &&
                       isfinite(reported[0]) && isfinite(reported[1]) && isfinite(reported[2]);
            if (resolved) memcpy(at, reported, sizeof(reported));
        }
        if (wide && !resolved && impulse_world_active(engine)) {
            resolved = core_pose_point_world(provider, ext, handle, point, at);
        }
        if (!resolved && impulse_world_active(engine) && ext->core_point_to_world != NULL) {
            float reported[3] = {NAN, NAN, NAN};
            resolved = ext->core_point_to_world(provider->user_data, handle, point, reported) &&
                       isfinite(reported[0]) && isfinite(reported[1]) && isfinite(reported[2]);
            if (resolved) {
                for (int i = 0; i < 3; i++) at[i] = reported[i];
            }
        }
        if (!wide && !resolved && impulse_world_active(engine)) {
            (void)core_pose_point_world(provider, ext, handle, point, at);
        }
        if (!impulse_world_active(engine)) return;
    }
    if (wide) {
        ext->push_world_f64(provider->user_data, handle, at, impulse);
    } else {
        const float rounded[3] = {(float)at[0], (float)at[1], (float)at[2]};
        provider->push(provider->user_data, handle, rounded, impulse);
    }
}

static void dispatch_impulse(nmo_engine_t *engine, const nmo_engine_physics_provider_t *provider,
                              const bb_physics_object_t *object, const nmo_engine_physics_push_t *inputs,
                              bool two_points, float magnitude)
{
    const nmo_object_id_t target = object->desc.entity;
    const bool self = inputs->referential == target;
    const nmo_engine_physics_provider_extensions_t *ext = &bb_physics_of(engine)->provider.extensions;
    const nmo_vector_t pos = bb_physics_to_world(engine, inputs->referential, inputs->position);
    nmo_engine_physics_impulse_t request = {.magnitude = magnitude, .point_in_core = self};
    bb_physics_set3(request.point, self ? inputs->position : pos);
    double *dir = request.world_direction;
    if (two_points) {
        nmo_vector_t to = bb_physics_to_world(engine, inputs->direction_ref, inputs->direction);
        dir[0] = (double)to.x - pos.x;
        dir[1] = (double)to.y - pos.y;
        dir[2] = (double)to.z - pos.z;
    } else {
        nmo_vector_t v = bb_physics_direction_to_world(engine, inputs->direction_ref, inputs->direction);
        dir[0] = v.x;
        dir[1] = v.y;
        dir[2] = v.z;
    }
    if (ext->apply_impulse != NULL) {
        ext->apply_impulse(provider->user_data, object->handle, &request);
        return;
    }
    /* PhysicsImpulse tests quad_length against a float cutoff before normalizing. */
    const double squared = dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2];
    double length = 1.0;
    if (squared <= 0.0001f) {
        dir[0] = 1.0;
        dir[1] = dir[2] = 0.0;
    } else {
        length = sqrt(squared);
    }
    for (int k = 0; k < 3; k++) {
        dir[k] = dir[k] / length * magnitude;
    }
    /* Keep the entity-transformed point above for two-point direction. The
     * application point itself is core-relative when Referential is the target. */
    float push[3] = {(float)dir[0], (float)dir[1], (float)dir[2]};
    double at[3] = {pos.x, pos.y, pos.z};
    if (self && ext->push_core != NULL) {
        nmo_matrix_t world = {0};
        nmo_vector_t axes[3];
        (void)bb_physics_world_of(engine, target, &world);
        for (int i = 0; i < 3; i++) {
            axes[i] = bb_physics_row(&world, i);
            nmo_vector_normalize(&axes[i]);
        }
        float core_push[3];
        for (int i = 0; i < 3; i++) {
            core_push[i] = (float)(dir[0] * axes[i].x + dir[1] * axes[i].y + dir[2] * axes[i].z);
        }
        ext->push_core(provider->user_data, object->handle, request.point, core_push, push);
        return;
    }
    if (self && known_core_center(object)) {
        nmo_matrix_t world;
        if (bb_physics_world_of(engine, target, &world)) {
            /* A creation pose or current publication outranks scene edits.
             * A missing publication after a step may hide movement. */
            const bool fresh = object->has_fallback_pose && object->fallback_pose_frame == nmo_engine_frame(engine);
            const nmo_matrix_t *pose = fresh ? &object->fallback_pose : &world;
            known_core_point_world(pose, inputs->position, object->desc.shift_mass_center, at);
        }
    }
    push_world_impulse(engine, provider, object->handle, self ? &inputs->position : NULL, at, push);
}

bool nmo_engine_physics_apply_impulse(nmo_engine_t *engine, nmo_object_id_t target,
    const nmo_engine_physics_push_t *inputs, bool two_points, bool constant)
{
    bb_physics_t *physics = bb_physics_of(engine);
    const float magnitude = constant ? inputs->magnitude * physics->physics_delta : inputs->magnitude;
    int32_t index = bb_physics_profiled_object(engine, target);
    if (index < 0 || NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[index].desc.fixed) return false;

    const nmo_engine_physics_provider_t *provider = bb_physics_provider_of(engine);
    if (provider != NULL) {
        void *handle = NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[index].handle;
        begin_provider_call(engine, physics);
        if (provider->wake_up != NULL) {
            provider->wake_up(provider->user_data, handle);
            index = bb_physics_live_object(engine, target);
        }
        if (impulse_world_active(engine) && index >= 0 && NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[index].handle == handle) {
            dispatch_impulse(engine, provider, &NMO_ARRAY_DATA(bb_physics_object_t, &physics->objects)[index], inputs, two_points, magnitude);
        }
        end_provider_call(engine, physics);
        if (nmo_engine_is(engine, NMO_ENGINE_SHUTTING_DOWN)) return false;
    }
    return true;
}

bool nmo_engine_physics_prepare_binding(nmo_engine_block_t *block)
{
    return nmo_engine_block_binding(block) != NULL;
}

bool nmo_engine_physics_binding_active(nmo_engine_block_t *block)
{
    const int32_t *slot = nmo_engine_block_binding(block);
    return slot != NULL && *slot != 0;
}

void nmo_engine_physics_cancel_request(nmo_engine_block_t *block)
{
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    bb_physics_clear_calls(engine, bb_physics_of(engine), nmo_engine_block_id(block));
}

void nmo_engine_physics_request(nmo_engine_block_t *block, nmo_engine_physics_request_t request)
{
    if (request != NMO_ENGINE_PHYSICS_REQUEST_BUOYANCY ||
        !buoyancy_installed(nmo_engine_block_engine(block), block)) {
        physics_call(block, request);
    }
}

void nmo_engine_physics_request_constraint(nmo_engine_block_t *block, nmo_engine_physics_constraint_kind_t kind)
{
    physics_call(block, kind);
}

void nmo_engine_physics_stop_constraint(nmo_engine_block_t *block)
{
    int32_t *slot = nmo_engine_block_binding(block);
    if (slot == NULL || *slot == 0) return;
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    bb_physics_t *physics = bb_physics_of(engine);
    bb_physics_constraint_t *record =
        &NMO_ARRAY_DATA(bb_physics_constraint_t, &physics->constraints)[*slot - 1];
    *slot = 0;
    if (bb_physics_busy(physics)) {
        record->release_pending = true;
        physics->releases_pending = true;
    } else {
        begin_provider_call(engine, physics);
        bb_physics_release_constraint(record, bb_physics_provider_of(engine));
        end_provider_call(engine, physics);
    }
}

void nmo_engine_physics_stop_listener(nmo_engine_block_t *block)
{
    const int32_t *slot = nmo_engine_block_binding(block);
    if (slot != NULL && *slot != 0) {
        release_collision_listener(nmo_engine_block_engine(block), (size_t)*slot - 1u);
    }
}

void nmo_engine_physics_stop_contact(nmo_engine_t *engine, nmo_object_id_t behavior, bool pulse_off)
{
    if (engine == NULL || behavior == 0) return;
    int32_t node = nmo_engine_find_node(engine, behavior);
    if (node < 0) return;
    nmo_engine_block_t block = {engine, node};
    const int32_t *slot = nmo_engine_block_binding(&block);
    if (slot == NULL || *slot == 0) return;
    nmo_object_id_t target = nmo_engine_block_target(&block);
    if (target != 0) (void)bb_physics_profiled_object(engine, target);
    release_contacts(engine, (size_t)*slot - 1u, pulse_off);
}

void nmo_engine_physics_stop_buoyancy(nmo_engine_t *engine, nmo_object_id_t behavior)
{
    if (engine == NULL || behavior == 0) return;
    int32_t node = nmo_engine_find_node(engine, behavior);
    if (node < 0) return;
    nmo_engine_block_t block = {engine, node};
    nmo_object_id_t *body = nmo_engine_block_state(&block, 0);
    if (body != NULL) *body = 0;
}

void nmo_engine_physics_profile_lookup(nmo_engine_t *engine, nmo_object_id_t entity)
{
    (void)bb_physics_profiled_object(engine, entity);
}

bool nmo_engine_physics_retire_binding(nmo_engine_block_t *b, uint32_t message)
{
    if (message != NMO_ENGINE_MSG_RESET && message != NMO_ENGINE_MSG_DETACH &&
        message != NMO_ENGINE_MSG_DELETE) return false;
    nmo_engine_t *engine = nmo_engine_block_engine(b);
    bb_physics_t *physics = bb_physics_of(engine);
    if (physics->resetting) return false;
    /* A Context reset during simulation cleans up at the deferred PostReset. */
    if (message == NMO_ENGINE_MSG_RESET && nmo_engine_is(engine, NMO_ENGINE_RESETTING) && bb_physics_busy(physics)) return false;
    bb_physics_clear_calls(engine, physics, nmo_engine_block_id(b));
    return true;
}

void nmo_engine_physics_reset(nmo_engine_t *engine)
{
    bb_physics_reset_world(engine, BB_PHYSICS_WORLD_RESET_REOPEN);
}

void nmo_engine_physics_set_globals(nmo_engine_t *engine, const nmo_vector_t *gravity, float factor)
{
    bb_physics_t *physics = bb_physics_of(engine);
    const nmo_engine_physics_provider_t *provider = bb_physics_provider_of(engine);
    if (factor < 0.0f) factor = 0.0f;
    physics->time_factor = factor * 0.001f;
    bb_physics_set3(physics->gravity, *gravity);
    if (provider != NULL && provider->set_gravity != NULL) {
        begin_provider_call(engine, physics);
        provider->set_gravity(provider->user_data, physics->gravity);
        end_provider_call(engine, physics);
    }
}

void nmo_engine_physics_reset_profiler(nmo_engine_t *engine)
{
    bb_physics_reset_profiler(bb_physics_of(engine));
}

void nmo_engine_physics_read_profiler(const nmo_engine_t *engine,
    nmo_engine_physics_profiler_stats_t *out)
{
    if (engine == NULL || out == NULL) return;
    const bb_physics_t *physics = bb_physics_of(engine);
    if (physics == NULL) {
        *out = (nmo_engine_physics_profiler_stats_t){0};
        return;
    }
    *out = (nmo_engine_physics_profiler_stats_t){
        .has_physics_calls = physics->has_physics_calls,
        .physicalize_calls = physics->physicalize_calls,
        .dephysicalize_calls = physics->dephysicalize_calls,
        .has_physics_time = physics->has_physics_time,
        .dephysicalize_time = physics->dephysicalize_time,
    };
}

