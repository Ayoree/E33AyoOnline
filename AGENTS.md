# E33AyoOnline

## Build and test

Use an x64 Visual Studio developer shell with the C++ build tools and Windows SDK.
Put clang-cl 22+, CMake 4.1+ and Ninja on `PATH`. Run from `code/`.

```powershell
cmake --preset clang
cmake --build --preset debug
ctest --preset test-debug
```

`cmake --workflow --preset check` builds and tests Debug and Release without the game.
To build the mod alone, run `cmake --preset clang -DE33_BUILD_TESTS=OFF` followed by
`cmake --build --preset release --target e33_package`. Reconfigure with `-DE33_BUILD_TESTS=ON` before testing.
The Release package is in `code/build/clang/Release/`. Keep the matching PDBs from `code/build/clang/symbols/Release/`
for crash analysis. Leave deployment and game launches to the user.

## Development

- Keep module dependencies in `code/cmake/Modules.cmake`. Public headers live in each module's `include/e33/` directory.
- Use C++26 and clang-format 22. Keep comments short and in English.
- Add regression tests under `code/tests/`. Keep network test fixtures out of the mod.
- Bump `protocol::version` in `code/src/net/protocol.hpp` when the wire format or its meaning changes.
- Keep `code/Config.example.toml` in sync with player settings. Keep local paths, private notes and game files out of the repository.
