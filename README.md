# libnmo-bb

The Virtools building blocks for [libnmo-engine](https://github.com/doyaGu/libnmo-engine), and the
programs that run documents with them.

| Directory | Target | What it is |
|---|---|---|
| `src/bb/virtools` | `nmo_bb_virtools` | The stock Virtools blocks and parameter operations |
| `src/bb/terratools` | `nmo_bb_terratools` | The TT toolbox |
| `src/bb/physics` | `nmo_bb_physics` | The physics blocks |
| `run` | `nmo_cli` | The program `nmo`: libnmo's commands and `nmo behavior run` |
| `apps/web` | `nmo_player` | The player, in a browser or a window (`NMO_PLAYER`) |
| `apps/ballance` | | The Ballance checkpoint harness |
| `tools` | | Probes that compare blocks with the original DLLs |

A shared build (`NMO_BUILD_SHARED=ON`) puts the packs in one library, `nmo_bb`.

## Building

```bash
cmake -S . -B ../libnmo-bb-build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build ../libnmo-bb-build
ctest --test-dir ../libnmo-bb-build
```

The engine comes from `NMO_ENGINE_SOURCE`, else from a checkout beside this one
(`../libnmo-engine`), else from a download of the revision in `LIBNMO_ENGINE_REVISION`. The engine
finds libnmo the same way. With `-DNMO_USE_INSTALLED=ON` the packs build against installed packages
instead, without the programs and tests.

`cmake --install` on a build from sources installs libnmo, the engine, the packs and `nmo` together.

## Using it

```cmake
find_package(libnmo 0.3 CONFIG REQUIRED COMPONENTS engine bb_virtools)
target_link_libraries(app PRIVATE nmo::engine nmo::bb_virtools)
```

The options and the control protocol of `nmo behavior run` are in libnmo's
[CLI reference](https://github.com/doyaGu/libnmo/blob/main/docs/cli-reference.md). Its option list is
part of libnmo's command table (`cli/nmo_command_registry.c`), which the shell completions are made
from, so a new option is added there first. MIT license, as libnmo.
