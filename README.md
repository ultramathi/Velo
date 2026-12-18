# Velo 1.0

**A zero-dependency declarative language (`*.velo`) and pure C11 ahead-of-time compiler targeting native iOS Metal, Android Vulkan 1.1, macOS AppKit/Metal, and standalone HTML5 WebGL2 — built without `node_modules`, Cargo, CocoaPods, SPM, or Gradle.**

Velo ranks **#1 across all 26 tested frameworks** in the **[GameBench / Ironwood Mobile 3D Benchmark Suite](https://github.com/ultramathi/GameBench)** ([Interactive Results](https://ultramathi.github.io/GameBench/)).

---

## How Fast Is Velo? (`Ironwood = TimberBench + MustangBench`)

Benchmarked on physical hardware (**iPhone 14** Apple A15 & **Lenovo Tab TB336FU** Mali-G57) running identical SHA-256-verified Blender `.glb` assets:

| Rank | Framework | Ironwood Index | TimberBench (`594` physics meshes) | MustangBench (`2.25M` tris 10×) | Workspace Size |
| ---: | :--- | ---: | ---: | ---: | ---: |
| **1** | **Velo (`.velo` -> Metal / Vulkan 1.1)** | **96.9** | **94.8** (`102.60 FPS` And / `60.10 FPS` iOS) | **99.0** (`21.50 FPS` 10× And / `60.10 FPS` iOS) | **17.5 MB** |
| 2 | Sokol (Native C) | 81.0 | 85.3 | 76.7 (`12.16 FPS` 10× And) | 36.6 MB |
| 3 | Nilk (Rust Native) | 78.2 | 83.0 | 73.4 | 150.7 MB |
| 4 | Expo 58 + expo-gl | 77.0 | 73.8 | 80.3 (`17.46 FPS` 10× And) | 1,293.1 MB |
| 5 | Loom 0.88 (RN C++ + GL) | 76.3 | 73.2 | 79.4 (`16.89 FPS` 10× And) | 4,333.1 MB |
| 6 | Expo TypeGPU (Dawn WebGPU) | 75.0 | 70.7 | 79.3 (`12.26 FPS` 10× And) | 1,683.8 MB |
| — | Godot 4.7 | 56.4 | 63.1 | 49.7 | 587.2 MB |
| — | Bevy 0.18 | 36.0 | 41.6 | 30.5 | 1,568.5 MB |

On **iPhone 14 MustangBench (2.25M tris)**, Velo locks `60.10 FPS` (`59.75 FPS` 1% low) at just **`9.93%` single-core CPU** and **`114.39 MB` peak RAM** (`Nominal` thermals).

On **Levenshtein Distance CPU Benchmarks (`256,000` string pairs, identical checksum `2384000`)**, Velo compiles with zero-copy strings, compile-time loop bounds elision, `min3`, and 32/64-bit Myers bit-parallel builtins via `--target cli`:
- **Velo pure `.velo` Myers-32:** **`6.90 ms`** (`342×` faster than Python, **`2.4×` faster than raw C `-O3` scalar DP**)
- **Velo stdlib `str_levenshtein` (64-bit Myers):** **`9.69 ms`** (`244×` faster than Python)
- **Raw C (`clang -O3`) Scalar DP:** `16.80 ms`
- **Velo pure `.velo` Scalar DP:** `26.02 ms` (`2.3×` faster than Node.js V8 `60.71 ms`)
- **Python 3 Scalar DP:** `2,364.22 ms`

See [docs/BENCHMARKS.md](docs/BENCHMARKS.md) and **[ultramathi/GameBench](https://github.com/ultramathi/GameBench)** for full details.

---

## Why Velo Ships Faster & Smaller

1. **Zero Package Bloat:** Single C11 compiler (`bin/veloc`, ~200 KB) compiles `.velo` straight to static C11 or ES6 Canvas/WebGL2 + native platform shells — **no npm, Cargo, Pods, SPM, or Gradle wrapper**.
2. **Explicit State Machines Everywhere:** Android Vulkan surface/command lifecycle ([`velo_lifecycle.h`](runtime/velo_lifecycle.h)), simulation phase transitions (`VeloBenchPhase` in [`velo_sim.h`](runtime/velo_sim.h)), and per-slot Metal/Vulkan uniform rings prevent dropped inputs and multi-frame UBO races.
3. **Mobile-First GPU Pipeline ([`velo_glb.h`](runtime/velo_glb.h), [`velo_metal.m`](runtime/velo_metal.m), [`velo_vulkan.c`](runtime/velo_vulkan.c)):**
   - Split position (`12 B`) and attribute (`16 B`) vertex streams + **4-byte 16-bit octahedral normals** (`VeloNormOct`).
   - Lossless position-only 16-bit shadow deduplication ordered with **Tom Forsyth's 32-entry vertex cache optimizer**.
   - **1024x1024 4-tap rotated Poisson hardware-PCF shadows** on both iOS Metal (with Memoryless TBDR Depth) and Android Vulkan 1.1 TBDR (`VK_ATTACHMENT_LOAD_OP_DONT_CARE`, FP16 PBR shaders, CPU-premultiplied `MVP`, lossless normal-cone + frustum cluster culling).

---

## Quick Start

```sh
# 1. Build the Velo C11 compiler (requires only cc & make)
make

# 2. Scaffold a new project (templates: app, game3d, game2d)
./bin/veloc new my_game --template game3d

# 3. Type-check and run headless (native C11)
./bin/veloc check my_game/app.velo
./bin/veloc run examples/neon_dodge_3d.velo --headless --frames 30

# 4. Build standalone web bundle (zero bundler, single HTML)
./bin/veloc build examples/neon_dodge_3d.velo --target web -o dist/web

# 5. Build native macOS, Android APK (without Gradle), or signed iOS .app
./bin/veloc build examples/taskflow.velo --target macos -o dist/macos
./bin/veloc build examples/taskflow.velo --target android -o dist/android
VELO_IOS_TEAM=<YOUR_APPLE_TEAM_ID> ./bin/veloc build examples/taskflow.velo --target ios -o dist/ios
```

Try [Coin Trail](examples/coin_trail.velo) with `./bin/veloc build examples/coin_trail.velo --target web -o dist/coins`. Open `dist/coins/index.html` and switch cameras to inspect the [lighting and instanced meshes](docs/LANGUAGE.md#webgl2-lighting-and-repeated-meshes).

On macOS with WebGL2 available, run `swift tests/webgl_smoke.swift dist/web/index.html` against the Neon Dodge build from step 4. This checks rendered pixels and draw batches in WebKit.

Run the 15-stage compiler, sanitizer (ASan + UBSan), fuzzer (300 cases), C-vs-JS differential, and runtime unit test suite:

```sh
bash tests/run_tests.sh
```

---

## Repository Layout

- [`compiler/`](compiler/) — Lexer, recursive-descent parser, semantic type-checker, C11 & JS code generators, and zero-Gradle/Xcode CLI (`veloc`).
- [`runtime/`](runtime/) — Core stdlib ([`vl_core.h`](runtime/vl_core.h)), two-pass Flexbox UI engine ([`vl_ui.h`](runtime/vl_ui.h)), procedural 3D primitives ([`vl_meshes.h`](runtime/vl_meshes.h)), GLB loader + Forsyth/cluster optimizer ([`velo_glb.h`](runtime/velo_glb.h)), explicit lifecycle machine ([`velo_lifecycle.h`](runtime/velo_lifecycle.h)), Apple Metal host ([`velo_metal.m`](runtime/velo_metal.m), [`vl_platform_apple.m`](runtime/vl_platform_apple.m)), and Android Vulkan 1.1 host ([`velo_vulkan.c`](runtime/velo_vulkan.c), [`vl_platform_android.c`](runtime/vl_platform_android.c)).
- [`examples/`](examples/) — Complete `.velo` applications (`taskflow.velo`, `neon_dodge_3d.velo`, `synth_calc.velo`, `velocopy.velo`) and legacy benchmark scene [`app/log_cutter.velo`](app/log_cutter.velo).
- [`docs/`](docs/) — [Language Specification](docs/LANGUAGE.md), [Security Audit](docs/SECURITY_AUDIT.md), and [Ironwood Benchmark Summary](docs/BENCHMARKS.md).
- [`tooling/vscode-velo/`](tooling/vscode-velo/) — TextMate grammar & language config for VS Code.
- [`tests/`](tests/) — 15-stage test runner, compiler fuzzer, security regression suite, differential C11/JS oracle, and ASan+UBSan runtime tests.

## License

MIT License — see [LICENSE](LICENSE).
