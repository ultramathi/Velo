# Velo 1.0 Language & Framework Reference

**Velo** (`.velo`) is a statically typed, zero-dependency, ahead-of-time (AOT) compiled language and cross-platform runtime for building native **apps**, **2D canvas tools**, and **3D PBR games** from a single `.velo` source file.

Velo compiles without `node_modules`, Rust/Cargo, Gradle, or CocoaPods:
- **macOS (`--target macos`)**: Standalone native Mach-O binary using **Metal** + **CoreGraphics/CoreText** + **CoreAudio**
- **iOS (`--target ios`)**: Signed `.app` bundle using **Metal** (`MTLStorageModeMemoryless` depth) + **UIKit/CoreText** + `UISceneDelegate`
- **Android (`--target android`)**: Signed `.apk` (~48–52 KB) using **Vulkan 1.1 TBDR** (`D16_UNORM` transient depth) + JNI **Canvas** + `AudioTrack` — zero Gradle
- **Web (`--target web`)**: Single-file standalone `index.html` using **WebGL2** + **Flexbox DOM** + **WebAudio** + `localStorage` + `fetch()`
- **Headless (`--headless`)**: Pure C11 simulation binary verified with `-Wall -Wextra -Werror -std=c11`

---

## 1. Program Structure

Every Velo 1.0 source file consists of clean top-level declarations:

```velo
app "My App" {
    id: "com.example.myapp",
    version: "1.0.0",
    width: 1280,
    height: 800,
    target_fps: 90,
    dark: true,
}

enum Mode { Play, Pause }

struct Item {
    title: string,
    score: int,
    active: bool,
}

mesh box_mesh = primitive("cube")

state {
    mode: Mode = Mode.Play,
    pos: vec3 = vec3(0.0, 1.0, 0.0),
    items: Item[8],
}

fn reset() {
    pos = vec3(0.0, 1.0, 0.0)
}

on init {
    scene_clear(#0b1220)
    scene_camera(vec3(0.0, 4.0, 8.0), vec3(0.0, 0.0, 0.0), 45.0)
}

on update(dt: float) {
    // Runs every frame
}

on draw3d {
    draw_mesh(box_mesh, pos, vec3(0.0, 0.0, 0.0), vec3(1.0, 1.0, 1.0), #06d6a0)
}

ui {
    column(padding: 20, gap: 12) {
        text("My App", size: 22, bold: true)
        button("Reset", on_click: reset)
    }
}
```

### App Metadata (`app "..." { ... }`)
| Property | Type | Meaning |
| :--- | :--- | :--- |
| `id` | `string` | Bundle / application ID (`com.domain.app`) |
| `version` | `string` | Semantic version (`"1.0.0"`) |
| `width`, `height` | `int` | Initial desktop/web viewport dimensions |
| `target_fps` | `int` | Target frame rate (`60`, `90`, `120`) |
| `dark` | `bool` | Dark appearance preference |

---

## 2. Type System & Expressions

### Types
- **Primitives:** `int`, `float`, `bool`, `string`, `void`
- **Math Vectors & Colors:** `vec2`, `vec3`, `vec4`, `color` (hex literals `#RRGGBB` and `#RRGGBBAA` have type `color`, e.g. `#06d6a0`)
- **Composite Types:** `enum Name { A, B }`, `struct Name { field: Type, ... }`, and fixed-size arrays `Type[N]`

### Operators & Control Flow
- Arithmetic: `+`, `-`, `*`, `/`, `%` (including `vec2`/`vec3` elementwise `+`, `-`, `*` scalar)
- Compound assignment: `+=`, `-=`, `*=`, `/=`
- Comparisons & logic: `==`, `!=`, `<`, `<=`, `>`, `>=`, `&&`, `||`, `!`
- Ternary conditional expression: `cond ? a : b`
- Variables: `let x = 10` or `let v: float = 0.5`
- Branching & loops: `if ... { ... } else { ... }`, `for i in 0..N { ... }`, `while cond { ... }`, `break`, `continue`, `return`

---

### Strings and indexing

Native and web string operations use UTF-8 bytes. For `"தமிழ்"`, `str_len` returns 15 and `str_byte(s, 0)` returns 224. `str_byte` returns zero outside the string. Edit distance counts byte edits. For user-facing character counts, use an appropriate Unicode segmentation library in the host.

A string value holds up to **511 UTF-8 bytes**. Values are copied into native state and UI nodes. A longer string literal, concatenation or formatted result reports an error and yields an empty string. This avoids silently keeping a partial character. Rebuild generated headers and native hosts together after updating.

Array indices must satisfy `0 <= index && index < length`. Out-of-range reads and writes terminate the native program with an error or throw a JavaScript `RangeError`. For deliberate edge selection use `items[clamp(index, 0, 3)]` on a four-element array.

### Static GLB meshes

```velo
app "Viewer" { id: "org.example.viewer", assets: "models" }
mesh part = glb("part.glb")
```

Resolve `models/part.glb` relative to the directory containing the source file. The default asset folder is `assets`. The compiler reads the model during `check`, `emit` and `build` and embeds object-space geometry directly in generated native headers and web output. Missing or unsupported files fail the build. Use `draw_mesh` for placement, scale and tint.

- Use GLB 2.0 with one mesh, one embedded buffer and triangle primitives. Unsigned 8/16/32-bit indices or unindexed triangles work. Supply float VEC3 positions. Float normals and float VEC2 texture coordinates are optional. The importer computes missing normals.
- Bake transforms into the mesh before export. This path imports geometry only. It does not apply node transforms, animation, skinning, materials or textures. Export uncompressed geometry without sparse accessors or required extensions.
- Limits are 32 MiB per file and 64 mesh declarations, one million imported vertices and three million imported indices per app.

### Toolchain settings

Set `CC` to a compiler executable for CLI and headless builds. Set `VELO_ROOT` to the checkout when running a copied compiler outside the project.

Android builds use `ANDROID_HOME` or `ANDROID_SDK_ROOT`, with defaults of `~/Android/Sdk` on Linux and `~/Library/Android/sdk` on macOS. Set `ANDROID_NDK_HOME` or `ANDROID_NDK_ROOT` for a standalone NDK. The default SDK components are NDK 28.2.13676358, build tools 36.0.0 and platform 35. Override those with `VELO_NDK_VERSION`, `VELO_BUILD_TOOLS` and `VELO_ANDROID_API`. The native target remains arm64 API 29.

The standard Android target uses `~/.android/debug.keystore`. If it is missing, the build generates a temporary debug key with the JDK’s `keytool`, verifies the APK and deletes the temporary key. Keep a persistent debug keystore to install updates over previous builds. Use your own release signing process for distribution.

## 3. Lifecycle & Input Hooks

| Hook Signature | Triggered When |
| :--- | :--- |
| `on init { ... }` | Once at startup before the first frame |
| `on update(dt: float) { ... }` | Every frame with clamped delta time `dt` in seconds |
| `on draw3d { ... }` | Every frame to enqueue 3D meshes (`draw_mesh`) |
| `on tap(x: float, y: float) { ... }` | Pointer/touch down outside interactive UI controls |
| `on drag(x: float, y: float, dx: float, dy: float) { ... }` | Pointer/touch drag outside sliders |
| `on key(code: int, down: bool) { ... }` | Key press (`37..40` arrows, `65/68/87/83` A/D/W/S, `32` Space, `13` Enter) |
| `on http(id: int, status: int, body: string) { ... }` | Asynchronous HTTP GET response completes |

---

## 4. Declarative Flexbox UI (`ui { ... }`)

Velo includes a cross-platform Flexbox layout engine (`vl_ui.h` on C/Metal/Vulkan, reactive DOM on Web). Containers automatically adapt across phones (`390pt`), tablets (`800dp`), and desktops (`1280px`).

### Container Widgets
- `column(...) { ... }`: Vertical flex stack
- `row(...) { ... }`: Horizontal flex row
- `stack(...) { ... }`: Z-layered overlay container
- `box(...) { ... }`: Generic wrapper (`flex`, `padding`, `width`, `height`, `bg`, `radius`)
- `card(...) { ... }`: Rounded card with translucent dark surface + border
- `scroll(...) { ... }`: Scrollable clipped viewport (auto-flexes vertically if `height` omitted)
- `spacer()`: Expands to fill available main-axis space

### Leaf Widgets
- `text(expr, size?, bold?, color?, flex?)`
- `button(label, on_click: fn_or_call, bg?, color?, flex?, radius?)`
- `input(placeholder, bind: state_str, bg?, color?)`
- `toggle(bind: state_bool, color?)`
- `slider(bind: state_float, min: a, max: b, color?)`
- `progress(val_float, max: max_float, color?)`
- `badge(label, bg?, color?)`
- `canvas(width?, height?, on_draw: draw_fn)` — calls `draw_fn(w: float, h: float)` using `canvas_*` 2D primitives
- `viewport3d()` — explicit 3D region marker

UI trees support inline `if cond { ... } else { ... }` and `for i in start..end { ... }` as well as parameterized actions such as `on_click: toggle_task(i)`.

### Layout Props
`padding`, `gap`, `flex`, `width`, `height`, `bg`, `color`, `radius`, `size`, `bold`, `justify: start|center|end|between`, `align: start|center|end|stretch`, `min`, `max`.

---

## 5. Built-in Standard Library

| Category | Builtins |
| :--- | :--- |
| **Constructors** | `vec2(x, y)`, `vec3(x, y, z)`, `vec4(x, y, z, w)`, `rgb(r, g, b)`, `rgba(r, g, b, a)`, `primitive("cube"\|"plane"\|"sphere"\|"cylinder")` |
| **Math & Bitwise** | `sin(x)`, `cos(x)`, `tan(x)`, `atan2(y, x)`, `sqrt(x)`, `pow(a, b)`, `floor(x)`, `ceil(x)`, `abs(x)`, `min(a, b)`, `min3(a, b, c)`, `max(a, b)`, `clamp(v, lo, hi)`, `lerp(a, b, t)`, `to_int(v)`, `to_float(v)`, `band(a, b)`, `bor(a, b)`, `bxor(a, b)`, `bnot(a)`, `shl(a, n)`, `shr(a, n)`, `popcount(a)` |
| **Vectors & Physics** | `dot(a, b)`, `cross(a, b)`, `length(v)`, `normalize(v)`, `aabb_overlap(c1, h1, c2, h2)`, `sphere_overlap(c1, r1, c2, r2)`, `ray_plane_hit(sx, sy, y_plane)` |
| **RNG & Strings** | `srand(seed)`, `rand()`, `rand_range(lo, hi)`, `rand_int(lo, hi)`, `fmt(pattern, ...)`, `str_len(s)`, `str_eq(a, b)`, `str_concat(a, b)`, `str_byte(s, i)`, `str_levenshtein(a, b)` |
| **3D Scene** | `scene_clear(col)`, `scene_camera(eye, target, fov)`, `scene_sun(pos, target, col, ortho)`, `scene_fill(dir, col)`, `scene_ambient(col)`, `draw_mesh(m, pos, rot, scale, tint)` |
| **2D Canvas** | `canvas_rect(x, y, w, h, col)`, `canvas_circle(x, y, r, col)`, `canvas_line(x1, y1, x2, y2, thickness, col)`, `canvas_text(txt, x, y, size, col)` |
| **Platform & I/O** | `audio_beep(freq, dur)`, `audio_sfx(name)`, `store_set_str(k, v)`, `store_get_str(k, def)`, `store_set_int(k, v)`, `store_get_int(k, def)`, `http_get(url)`, `haptic_tap()`, `time_now()`, `screen_width()`, `screen_height()`, `log_info(msg)` |

Note: `fmt` supports `{}` for `int`, `float`, `bool`, `string`, `vec2`, `vec3`, as well as precision specifiers like `{:.0f}` or `{:.2f}`.

### WebGL2 lighting and repeated meshes

The web target uses the scene lights from the 3D API. The sun shines from `pos` toward `target`. Its `ortho` argument sets the half-width of the square shadow projection in world units. Keep it close to the area where shadows matter to make good use of the 1024 × 1024 depth map. Fill and ambient light illuminate surfaces in shadow.

Consecutive calls to `draw_mesh` with the same mesh share a draw for up to 32 instances per pass. Transforms and tints can differ. Velo keeps submission order. [Coin Trail](../examples/coin_trail.velo) groups the rims, faces and symbols of its pickups by mesh. Tap the scene or use the button to switch between trail and first-person views.

![Coin Trail in WebKit with the original renderer on the left and the lit, capped cylinders and shadows on the right](coin-trail.png)

---

## 6. CLI Reference (`bin/veloc`)

```bash
veloc version
veloc new <dir> [--template app|game3d|game2d]
veloc check <file.velo>
veloc emit <file.velo> -o <out.h>
veloc run <file.velo> [--headless --frames N]
veloc build <file.velo> --target <macos|ios|android|web> [-o <out_dir>]
veloc test
```

Legacy TimberBench `.velo` benchmark scenes (e.g. `app/log_cutter.velo`) remain 100% compatible via automatic detection in `compiler/velo_legacy.c`.
