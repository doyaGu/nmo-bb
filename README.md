# nmo-bb

The Virtools building blocks for [nmo-engine](https://github.com/doyaGu/nmo-engine). The programs
that run documents with them are [nmo-cli](https://github.com/doyaGu/nmo-cli) and
[nmo-player](https://github.com/doyaGu/nmo-player).

| Directory | Target | What it is |
|---|---|---|
| `src/bb/virtools` | `nmo_bb_virtools` | The stock Virtools blocks and parameter operations |
| `src/bb/terratools` | `nmo_bb_terratools` | The TT toolbox |
| `src/bb/physics` | `nmo_bb_physics` | The physics blocks |
| `tools` | | Probes that compare blocks with the original DLLs |

A shared build (`NMO_BUILD_SHARED=ON`) puts the packs in one library, `nmo_bb`.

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

## Using it

```cmake
find_package(libnmo 0.3 CONFIG REQUIRED COMPONENTS engine bb_virtools)
target_link_libraries(app PRIVATE nmo::engine nmo::bb_virtools)
```

MIT license, as libnmo.
