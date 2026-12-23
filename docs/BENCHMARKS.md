# Velo Benchmarks (`Ironwood = TimberBench + MustangBench`)

All benchmarks were measured on physical consumer devices using identical canonical Blender `.glb` assets (verified by SHA-256 manifest hashes) across 26 frameworks on iOS and 22 frameworks on Android in **[GameBench](https://github.com/ultramathi/GameBench)** ([Live Interactive Report](https://ultramathi.github.io/GameBench/)).

- **iOS Device:** iPhone 14 (Apple A15 Bionic, 60 Hz display), profiled via Xcode `xctrace` Power Profiler + Metal GPU counters.
- **Android Device:** Lenovo Tab TB336FU (Mali-G57, 90 Hz display), profiled via `adb` telemetry (1-core CPU %, peak PSS MB, skin/GPU thermal sensors).

The mobile benchmark uses a dedicated renderer. Standard Velo apps use a separate static geometry path. Workspace size measures files on disk. Engine throughput can exceed the display refresh rate.

## Ironwood Cross-Platform Top 10 (Combined = 50% Timber + 50% Mustang)

| Rank | Framework | Ironwood Index | Timber Score | Mustang Score | Workspace Footprint |
| --- | --- | ---: | ---: | ---: | ---: |
| **#1** | **Velo (`.velo` -> Metal / Vulkan 1.1)** | **96.9** | **94.8** | **99.0** | **17.5 MB** |
| #2 | Sokol (Native C) | 81.0 | 85.3 | 76.7 | 36.6 MB |
| #3 | Nilk (Rust Native) | 78.2 | 83.0 | 73.4 | 150.7 MB |
| #4 | Expo 58 + expo-gl | 77.0 | 73.8 | 80.3 | 1,293.1 MB |
| #5 | Loom 0.88 (RN C++ + GL) | 76.3 | 73.2 | 79.4 | 4,333.1 MB |
| #6 | Expo TypeGPU (Dawn WebGPU) | 75.0 | 70.7 | 79.3 | 1,683.8 MB |
| #7 | Fyne 2.8.4 (Go UI) | 74.7 | 75.7 | 73.6 | 57.4 MB |
| #8 | NitroUI (Hermes + NitroModules) | 74.3 | 79.2 | 69.4 | 1,568.5 MB |
| #9 | NativeScript 9 (V8) | 73.3 | 78.8 | 67.9 | 238.1 MB |
| #10 | LynxJS 4 (PrimJS) | 72.8 | 75.8 | 69.7 | 809.4 MB |

*Full game engines for reference:* Godot 4.7 scored **56.4** overall (`59.97 FPS` iOS / `6–9 FPS` Mali-G57 Android), and Bevy 0.18.1 scored **36.0** overall (`wgpu` Metal/Vulkan).

## Suite-by-Suite Breakdown (`Velo`)

### 1. TimberBench (`594` Active PBR Meshes, Real-Time Log Splitting Physics)
- **iPhone 14 (iOS Metal):** `60.10 FPS` overall (`59.75` 1% low app / `60.1` Metal `xctrace`), `9.44%` CPU, `106.55 MB` RAM, `22.33 ms` latency, `0 -> 0 (Nominal)`.
- **Lenovo Tab (Android Vulkan 1.1 TBDR):** `102.60 FPS` overall (`86.09` 1% low), `29.60%` total CPU, `192.6 MB` PSS, `38.68°C` peak skin temp at full native `1600x2560`.

### 2. MustangBench (`224,947` -> `2,249,470` Triangles, `15` PBR Primitives, `1024x1024` 4-Tap PCF Shadows)
- **iPhone 14 (iOS Metal):** `60.10 FPS` overall (`60.10 FPS` at both `1×` and `10×`), **`59.75 FPS` 1% low**, **`9.93%` CPU**, **`114.39 MB` RAM**, `Nominal -> Nominal`.
- **Lenovo Tab (Android Vulkan 1.1 TBDR):** **`44.48 FPS` overall** (`73.16 FPS` `1×`, **`21.50 FPS` `10×`**), `11.66%` total CPU (`4.84%` app), `393.0 MB` PSS, `35.56°C` peak skin temp — beating `#2` TypeGPU (`31.21` overall / `12.26` 10×) and `#4` Expo+GL (`17.46` 10×) with lossless 4B octahedral normals, Forsyth shadow cache reordering, CPU-premultiplied `MVP`, and normal-cone + frustum cluster culling (zero geometry decimation).

See the complete methodology, 26-engine matrices, and 144 device screenshots in **[ultramathi/GameBench](https://github.com/ultramathi/GameBench)**.

---

## CPU benchmark — Levenshtein distance

Run from the repository root with a single host C compiler for both programs.

```sh
make
CC=clang bash benchmarks/compare.sh
```

[The C controls](../benchmarks/levenshtein.c) and [the Velo example](../examples/levenshtein_bench.velo) use all 256 ordered pairs of the same 16 ASCII words, repeated 1,000 times. Each program checks every unique pair against its scalar implementation before timing. The runner requires a checksum of 2,384,000 for each timed pass.

Compare scalar C with scalar Velo and C Myers-32 with Velo Myers-32. The Velo built-in is an additional result with a separate implementation. Elapsed times measure the loops within each process and exclude startup. For publication, report hardware, compiler version, medians and spread across repeated runs.

### Historical Apple Silicon results

| Algorithm | Velo | C with Clang -O3 |
| --- | ---: | ---: |
| Scalar dynamic programming | 26.02 ms | 16.80 ms |
| Myers-32 | 6.90 ms | No matched measurement |
| Built-in distance | 9.69 ms | — |

These numbers predate the matched controls and the string capacity change. The earlier 2.4× comparison used two different algorithms and cannot establish a language speedup.
