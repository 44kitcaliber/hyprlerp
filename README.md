# hyprlerp

A [Hyprland](https://github.com/hyprwm/Hyprland) fork built for the [Lerp](https://github.com/thelerp/lerp) desktop. Not affiliated with Hyprland or hyprwm.

It tracks upstream Hyprland releases and carries Lerp's compositor-side patches:

- Compositor Liquid Glass shader pass (`decoration.lerp_liquid.*`) and `lerp-blur-v1` Wayland protocol
- In-tree compositor titlebar decorations, traffic-light/button chrome, genie minimize, and window motion (`src/render/decorations/titlebar/`, formerly the archived `hyprdecor` plugin)
- Floating window edge/corner snapping, paired split resize, and 8-way border resize
- Native minimize, shared floating/maximized stacking, and modal parent handling
- Mission Control workspace/window overview
- `xdg-session-management` persistence and dead-locker recovery (`misc.allow_session_lock_restore`)

## Build

From the sibling [`lerp`](https://github.com/thelerp/lerp) repo (installs to `~/.local/share/lerp/hyprlerp`):

```sh
../lerp/compositor/build.sh
```

Or directly with CMake:

```sh
cmake -B build-lerp -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-lerp
```

Tests (`hyprland_gtests`):

```sh
cmake -B build-lerp-test -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=ON -DNO_UWSM=ON
cmake --build build-lerp-test --target hyprland_gtests -j"$(nproc)"
ctest --test-dir build-lerp-test --output-on-failure -R hyprland_gtests
```

## Related Repositories

- [`thelerp/lerp`](https://github.com/thelerp/lerp): Desktop engine (`Lerp.*` QML SDK, `SettingsCore`, `SysHelper`, greeter backend, `lerp-portal`, `lerp-up`, packaging, docs)
- [`thelerp/mac`](https://github.com/thelerp/mac): macOS-inspired Look implementing `look.toml`
- [`thelerp/quicklerp`](https://github.com/thelerp/quicklerp): Quickshell fork
- [`thelerp/greetlerp`](https://github.com/thelerp/greetlerp): `greetd` fork with opt-in seamless Wayland VT handover

## License

Based on [Hyprland](https://github.com/hyprwm/Hyprland) by Vaxry and contributors. `BSD-3-Clause`, see [`LICENSE`](LICENSE) and [`LICENSES/MIT-Hugeicons.txt`](LICENSES/MIT-Hugeicons.txt).
