/**
 * @file bb_fixture.h
 * @brief The engine fixture with every block pack registered, for the block tests.
 */

#ifndef NMO_TEST_BB_FIXTURE_H
#define NMO_TEST_BB_FIXTURE_H

#include "engine_fixture.h"

#include "bb/nmo_bb_physics.h"
#include "bb/nmo_bb_terratools.h"
#include "bb/nmo_bb_virtools.h"

static inline nmo_status_t fixture_register_packs(nmo_engine_t *engine)
{
    nmo_status_t status = nmo_bb_virtools_register(engine);
    if (status == NMO_OK) {
        status = nmo_bb_physics_register(engine);
    }
    return status == NMO_OK ? nmo_bb_terratools_register(engine) : status;
}

static inline void fixture_commit(engine_fixture_t *f, const nmo_engine_options_t *options)
{
    fixture_make_engine(f, options, fixture_register_packs);
}

#ifdef NMO_HAS_CHECKPOINTS
static inline bool fixture_ckpt_ready(const void *provider)
{
    return provider != NULL;
}

static inline void *fixture_ckpt_capture(void *provider, const void *root)
{
    (void)root;
    return provider;
}

static inline bool fixture_ckpt_belongs(const void *provider, const void *root)
{
    return provider != NULL && root == provider;
}

static inline bool fixture_ckpt_matches(const void *provider, const void *image)
{
    return provider != NULL && image == provider;
}

static inline size_t fixture_ckpt_bytes(const void *image, nmo_engine_checkpoint_stats_t *stats)
{
    (void)image;
    (void)stats;
    return 0u;
}

static inline size_t fixture_ckpt_workspace_bytes(const void *provider)
{
    (void)provider;
    return 0u;
}

static inline bool fixture_ckpt_prepare(void *provider, const void *image, void **out_token)
{
    if (provider == NULL || image != provider || out_token == NULL) {
        return false;
    }
    *out_token = provider;
    return true;
}

static inline void fixture_ckpt_abort(void *provider, void *token)
{
    (void)provider;
    (void)token;
}

static inline void fixture_ckpt_commit(void *provider, void *token)
{
    (void)provider;
    (void)token;
}

static inline void fixture_ckpt_destroy(void *image)
{
    (void)image;
}

static inline const nmo_engine_checkpoint_provider_t *fixture_checkpoint_ops(void)
{
    static const nmo_engine_checkpoint_provider_t ckpt_ops = {
        .ready = fixture_ckpt_ready,
        .capture = fixture_ckpt_capture,
        .belongs = fixture_ckpt_belongs,
        .matches = fixture_ckpt_matches,
        .bytes = fixture_ckpt_bytes,
        .workspace_bytes = fixture_ckpt_workspace_bytes,
        .prepare = fixture_ckpt_prepare,
        .abort = fixture_ckpt_abort,
        .commit = fixture_ckpt_commit,
        .destroy = fixture_ckpt_destroy,
    };
    return &ckpt_ops;
}

static inline void fixture_attach_stub_checkpoint_provider(engine_fixture_t *f)
{
    static int stub_tag = 1;
    const nmo_engine_physics_provider_t phys = {
        .user_data = &stub_tag,
    };
    ASSERT_EQ(NMO_OK, nmo_engine_replace_physics_checkpoint_provider(
                          f->engine, &phys, NULL, NULL, fixture_checkpoint_ops()));
}
#endif

#endif /* NMO_TEST_BB_FIXTURE_H */
