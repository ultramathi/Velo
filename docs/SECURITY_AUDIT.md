# Velo 1.0 Security Audit & Hardening Report

This report summarizes the **5-pass offensive red-team, sanitizer, fuzzing, and differential audit** of Velo (`bin/veloc` compiler, C11/WebGL2 code generators, Apple Metal/iOS runtime, Android Vulkan/JNI runtime, and legacy GLB loader) performed with `orcarouter/Qwen4-35B-A3B-abliterated` and automated sanitizers/fuzzers, together with the implemented fixes and 15-stage verification.

---

## Audit Passes Conducted

1. **Pass 1 (Compiler Frontend & CLI):** `compiler/velo_cli.c`, `compiler/velo_lexer.c`, `compiler/velo_parser.c`, `compiler/velo_sema.c`, `compiler/velo_legacy.c`
2. **Pass 2 (Code Generators):** `compiler/velo_codegen_c.c`, `compiler/velo_codegen_js.c`
3. **Pass 3 (Runtimes & GLB Parser):** `runtime/vl_core.h`, `runtime/vl_ui.h`, `runtime/vl_platform_apple.m`, `runtime/vl_platform_android.c`, `android/src/com/velo/runtime/VeloUniversalActivity.java`, `runtime/velo_glb.h`
4. **Pass 4 (Patch Verification):** Re-audit of hardened compiler and runtime sources (which also caught a subtle unary-chain recursion bypass that was immediately patched in `compiler/velo_parser.c`).
5. **Pass 5 (ASan+UBSan, Fuzzing, Differential & Runtime Verification):** Expanded test harness to 15 stages with `-fsanitize=address,undefined`, C11-vs-JS differential checking (`tests/test_differential.velo` + `tests/run_js_diff.mjs`), negative diagnostic suite (`tests/neg/*.velo`), seeded parser/sema fuzzer (`tests/fuzz_velo.py`), and sanitized GLB/simulation/UI unit suite (`tests/test_runtime_unit.c`).

---

## Findings & Remediations

| ID | Severity | Component | Vulnerability Found | Fix Implemented |
| :--- | :---: | :--- | :--- | :--- |
| **F1** | Medium | `velo_cli.c`, `velo_legacy.c` | Unchecked `ftell() == -1` on pipes/FIFOs caused `malloc(0)` + `fread(..., SIZE_MAX)` heap overflow | Added bounded chunked streaming reader (`32 MB` cap) when `ftell < 0` in `cli_read_file`; reject non-seekable streams safely in `velo_legacy.c` |
| **F2** | High | `velo_cli.c` | `system(cmd)` in macOS/Android/iOS/headless/run/test paths allowed shell command injection via filenames or `-o` paths | Removed all `system()` calls in `velo_cli.c`; replaced with `fork()` + `execvp()` (`vl_exec_argv`), `vl_sanitize_stem`, and argv-passed Python APK zipping |
| **F3** | Medium | `velo_cli.c` | Unescaped `prog->id`, `prog->version`, `prog->name` could inject arbitrary XML/plist/YAML attributes into `AndroidManifest.xml`, `Info.plist`, or `project.yml` | Added `vl_valid_bundle_id`, `vl_valid_version`, XML entity escaping (`vl_fprint_xml_esc`), and quoted YAML properties |
| **F4** | Medium | `velo_parser.c` | Unbounded recursion on nested expressions/blocks/UI nodes (and Pass 4 `parse_unary` / `parse_type` chains) caused stack overflow DoS | Added `VL_MAX_PARSE_DEPTH` (`128`) guard across `parse_expr`, `parse_unary`, `parse_type`, `parse_block`, and `parse_ui_node` |
| **F5** | Low | `velo_cli.c` | Predictable `/tmp/vl_*_%d` staging paths susceptible to `/tmp` symlink races | Switched to `mkdtemp("/tmp/vl_*_XXXXXX")` + safe `vl_rm_rf` (`rm -rf -- <path>`) |
| **F6** | Medium | `velo_codegen_c.c` | Raw `prog->src_path` in `/* ... */` banner allowed comment injection via `*/`; unescaped `{:...}` specs could break string literals or pass `%n`; missing trigraph escaping | Added `emit_c_safe_comment`, strict `valid_fmt_spec` whitelist, `% -> %%` literal escaping, trigraph `? -> \?`, control char escaping, and `m->name` string escaping |
| **F7** | Medium | `velo_codegen_c.c`, `velo_codegen_js.c`, `vl_core.h` | Unchecked array indices and `vl_rand_int(INT_MIN, INT_MAX)` integer wrap -> `% 0` SIGFPE crash | Added checked `vl_idx(i, n)` / `_vl_idx(i, n)` on fixed arrays (now fail on invalid indices) and 64-bit span math in `vl_rand_int` |
| **F8** | Medium | `velo_codegen_js.c` | Potential XSS / `<script>` breakout via `<`, `>`, `&`, U+2028/U+2029, or unescaped quotes in HTML | Escaped `\x3C`, `\x3E`, `\x26`, `\u2028`, `\u2029`, and `&quot;` / `&#39;` cleanly in `emit_js_esc_str` / `emit_js_html_esc` |
| **F9** | Medium | `vl_platform_apple.m`, `vl_platform_android.c`, `VeloUniversalActivity.java`, `velo_codegen_js.c` | `http_get` permitted `file://` local file disclosure on Apple (`NSURLSession`) and followed redirects / arbitrary schemes | Enforced strict case-insensitive `http://` / `https://` scheme allowlists (`vl_url_is_http`) across Apple, Android C/Java, and Web JS; disabled implicit HTTP redirects on Android |
| **F10** | Medium | `vl_platform_android.c`, `VeloUniversalActivity.java` | Swapchain count `actual > 8` could overflow `sc_imgs[8]`/`sc_fbs[8]`; Java `onDraw` didn't verify `paintBuf.remaining()`; `onAudioBeep` `dur` unchecked | Clamped swapchain image count `<= 8`, checked `off + 44 + padded <= paint_cap` up front, bounded `paintBuf.remaining()` and `count <= 2048` in Java, and clamped audio duration |
| **F11** | High | `runtime/velo_glb.h` | `uint32_t` wrap in `20 + json_len + 8` allowed massive OOB `memcpy`, missing `bin_len` checks in `velo_get_tex_slice`/accessors, and unguarded NULL `cJSON` derefs | Validated GLB magic/version/chunk headers in `size_t` arithmetic, enforced `bin_len` bounds on all bufferViews/accessors/textures, checked every `cJSON` pointer, and capped mesh counts |
| **F12** | Low | `vl_platform_apple.m`, `vl_core.h` | `vl_m4_look` straight-up/down singularity; `VL_UI_MAX_NODES` aliasing last real node `511` | Matched Android `ref_up` fallback in `vl_m4_look`; added isolated `overflow_sink` in `VlUiCtx` and `VL_MAX_MESHES` clamping |
| **F13** | Medium | `compiler/velo_parser.c` | `new_expr` initialized `e->u.call.builtin_id` / `fn_idx` unconditionally across all union variants, corrupting inactive union fields (such as `EX_MEMBER` `is_enum_access`) | Switched `new_expr` to variant-specific union field initialization (`EX_CALL`, `EX_MEMBER`, `EX_IDENT`, `EX_STRUCT_LIT`) |
| **F14** | Low | `compiler/velo_legacy.c` | Negative floating-point literal (`t->num < 0.0`) cast directly to `uint32_t` triggered UBSan `float-cast-overflow` | Guarded conversion as `(t->num >= 0.0) ? (uint32_t)t->num : (uint32_t)(int32_t)t->num` |
| **F15** | Low | `compiler/velo_legacy.c` | `run_sh()` returned raw `system()` wait status (`status << 8`), causing shell `& 0xFF` truncation to mask failing subcommands (e.g. `xcodebuild` exit `65` -> `16640 & 0xFF == 0`) | Added `<sys/wait.h>` and decoded `WIFEXITED(rc) ? WEXITSTATUS(rc) : 1` cleanly in `run_sh()` |

---

## Automated Verification (`[1/15]`–`[15/15]` in `tests/run_tests.sh`)

Run `make clean && make test` (`ALL 15 VELO TEST SUITES PASSED!`):
- `[1/15]`–`[10/15]`: Clean `-Wall -Wextra -std=c11` compiler build, CLI version, legacy `app/log_cutter.velo` parity, `test_lang.velo` + negative diagnostics, 5-frame `-Wall -Wextra -Werror` headless execution, standalone WebGL2 JS `node --check`, `veloc new` templates (`app`, `game3d`, `game2d`), 3 showcase apps (headless, Web, macOS native), Android APK zip integrity (`taskflow.apk`), and signed iOS `.app` build.
- `[11/15]` Velo security regression suite: `tests/security/sec_fmt_and_oob.velo`, `tests/security/sec_xss.velo`, `tests/security/sec_cmdi.velo`, deep-nesting DoS rejection, and strict `velo_glb.h` compile check.
- `[12/15]` AddressSanitizer + UndefinedBehaviorSanitizer (`-fsanitize=address,undefined`) across `veloc`, legacy emission, `test_lang.velo`, and `sec_fmt_and_oob.velo`.
- `[13/15]` C11-vs-JS differential equivalence test (`tests/test_differential.velo` + `tests/run_js_diff.mjs`).
- `[14/15]` Negative diagnostics suite (`tests/neg/*.velo`) executed under ASan+UBSan.
- `[15/15]` Seeded compiler fuzzer (`tests/fuzz_velo.py`, `300` cases, `seed=0xDEADBEEF`, `0` crashes) + sanitized runtime/GLB unit suite (`tests/test_runtime_unit.c`: real Blender PBR GLB parity `4,626` verts / `22,626` indices / `27` dedup hits, `250` malformed/overflow GLB fuzz payloads, 50s deterministic sim + SoA sleeping `splits=186` `avg_fps=60.00` `asleep_peak=455/500`, and Flexbox UI overflow-sink check).
