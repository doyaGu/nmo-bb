# nmo-bb

The Virtools building blocks for [nmo-engine](https://github.com/doyaGu/nmo-engine). The programs
that run documents with them are [nmo-cli](https://github.com/doyaGu/nmo-cli) and
[nmo-player](https://github.com/doyaGu/nmo-player).

| Directory | Target | What it is |
|---|---|---|
| `src/bb/virtools` | `nmo_bb_virtools` | The stock Virtools blocks and parameter operations |
| `src/bb/terratools` | `nmo_bb_terratools` | The TT toolbox |
| `src/bb/physics` | `nmo_bb_physics` | The physics blocks and their manager |
| `src/physics_ivp` | `nmo_physics_ivp` | Physics on libivp (`NMO_IVP_SOURCE_DIR`) |
| `tools` | | Probes that compare blocks with the original DLLs |

A shared build (`NMO_BUILD_SHARED=ON`) puts the packs in one library, `nmo_bb`. `nmo_physics_ivp` is
always static and is not installed.

## Building

```bash
cmake -S . -B ../nmo-bb-build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build ../nmo-bb-build
ctest --test-dir ../nmo-bb-build
```

The engine comes from `NMO_ENGINE_SOURCE`, else from a checkout beside this one
(`../nmo-engine`), else from a download of the revision in `NMO_ENGINE_REVISION`. The engine
finds libnmo the same way. With `-DNMO_USE_INSTALLED=ON` the packs build against installed packages
instead, without tests.

`cmake --install` on a build from sources installs libnmo, the engine and the packs together.

## Physics on libivp

`NMO_IVP_SOURCE_DIR` builds `nmo_physics_ivp`, the provider that simulates the physics pack's objects with
[libivp](https://github.com/doyaGu/libivp). A host attaches it to an engine with `nmo_physics_ivp_attach()`
([`bb/nmo_physics_ivp.h`](include/bb/nmo_physics_ivp.h)); another simulation can take its place through
[`bb/nmo_physics.h`](include/bb/nmo_physics.h). With checkpoints it needs a libivp that has the checked
region image functions.

```bash
cmake -S . -B ../nmo-bb-build/checkpoints -DNMO_ENABLE_CHECKPOINTS=ON -DNMO_IVP_SOURCE_DIR=/path/to/libivp
cmake --build ../nmo-bb-build/checkpoints
```

libivp's own options apply. By default its internal state follows the reference. With
`-DIVP_STABLE_INTERNAL_STATE=ON` physics no longer depends on the history of containers and allocators,
which changes some trajectories from the reference; `IVP_EDIT_LOCALITY=ON` requires it.

An existing build directory keeps its options. A cache with the old `IVP_REFERENCE_INTERNAL_STATE` is
migrated to the inverse value of `IVP_STABLE_INTERNAL_STATE`, so it keeps its behavior; to change it to the
reference-compatible default, configure it with `-DIVP_STABLE_INTERNAL_STATE=OFF`. The configuration output
reports the value in use.

## Using it

```cmake
find_package(libnmo 0.3 CONFIG REQUIRED COMPONENTS engine bb_virtools)
target_link_libraries(app PRIVATE nmo::engine nmo::bb_virtools)
```

MIT license, as libnmo.
