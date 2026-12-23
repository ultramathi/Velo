#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."
VELOC="./bin/veloc"

echo "[1/15] Building bin/veloc clean (-Wall -Wextra -std=c11)..."
make clean >/dev/null
make

echo "[2/15] Checking version..."
$VELOC version | grep -q "Velo 1.0.0"

echo "[3/15] Checking legacy backward compatibility (app/log_cutter.velo)..."
$VELOC check app/log_cutter.velo
$VELOC emit app/log_cutter.velo -o /tmp/velo_legacy_check.h
test -f /tmp/velo_legacy_check.h
rm -f /tmp/velo_legacy_check.h

echo "[4/15] Checking Velo 1.0 test_lang.velo + core negative error cases..."
$VELOC check tests/test_lang.velo
for neg in tests/bad_syntax.velo tests/bad_type.velo tests/bad_undef.velo; do
    if $VELOC check "$neg" >/dev/null 2>&1; then
        echo "FAIL: $neg unexpectedly passed veloc check!"
        exit 1
    fi
done

echo "[5/15] Running headless native C11 test (5 frames, -Wall -Wextra -Werror)..."
OUT="$($VELOC run tests/test_lang.velo --headless --frames 5)"
echo "$OUT"
echo "$OUT" | grep -q "TEST_LANG_INIT fib=13 loaded=99 sc=(10.00,14.00,18.00) ok=true"
echo "$OUT" | grep -q "VELO_HEADLESS_OK frames=5 draw3d=4"

echo "[6/15] Building standalone web target + validating JS syntax with node --check..."
rm -rf /tmp/velo_test_web
$VELOC build tests/test_lang.velo --target web -o /tmp/velo_test_web
test -f /tmp/velo_test_web/index.html
python3 - <<'PY'
import re, subprocess, tempfile, os
html = open('/tmp/velo_test_web/index.html').read()
scripts = re.findall(r'<script>(.*?)</script>', html, re.S)
assert len(scripts) == 1
f = tempfile.NamedTemporaryFile(suffix='.js', mode='w', delete=False)
f.write(scripts[0]); f.close()
try:
    subprocess.run(['node', '--check', f.name], check=True)
finally:
    os.unlink(f.name)
PY
rm -rf /tmp/velo_test_web

echo "[7/15] Testing veloc new scaffolds (app, game3d, game2d)..."
for tmpl in app game3d game2d; do
    rm -rf "/tmp/velo_scaffold_$tmpl"
    $VELOC new "/tmp/velo_scaffold_$tmpl" --template "$tmpl" >/dev/null
    $VELOC check "/tmp/velo_scaffold_$tmpl/app.velo"
    $VELOC run "/tmp/velo_scaffold_$tmpl/app.velo" --headless --frames 2 >/dev/null
    rm -rf "/tmp/velo_scaffold_$tmpl"
done

echo "[8/15] Testing 4 showcase apps (check, headless, web, macOS native build)..."
mkdir -p /tmp/velo_test_macos
for app in taskflow neon_dodge_3d synth_calc coin_trail; do
    $VELOC check "examples/${app}.velo"
    $VELOC run "examples/${app}.velo" --headless --frames 10 >/dev/null
    rm -rf "/tmp/velo_test_web_${app}"
    $VELOC build "examples/${app}.velo" --target web -o "/tmp/velo_test_web_${app}" >/dev/null
    python3 -c "import re, subprocess, tempfile, os; h=open('/tmp/velo_test_web_${app}/index.html').read(); s=re.findall(r'<script>(.*?)</script>', h, re.S)[0]; f=tempfile.NamedTemporaryFile(suffix='.js',mode='w',delete=False); f.write(s); f.close(); subprocess.run(['node','--check',f.name], check=True); os.unlink(f.name)"
    if [ "$(uname -s)" = "Darwin" ]; then
        $VELOC build "examples/${app}.velo" --target macos -o /tmp/velo_test_macos >/dev/null
        test -x "/tmp/velo_test_macos/${app}"
    fi
    rm -rf "/tmp/velo_test_web_${app}"
done
rm -rf /tmp/velo_test_macos

echo "[9/15] Testing Android APK build + VS Code extension JSON validity..."
python3 -m json.tool tooling/vscode-velo/package.json >/dev/null
python3 -m json.tool tooling/vscode-velo/language-configuration.json >/dev/null
python3 -m json.tool tooling/vscode-velo/syntaxes/velo.tmLanguage.json >/dev/null
if command -v javac >/dev/null 2>&1 && { [ -n "${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}" ] || [ -d "$HOME/Library/Android/sdk" ]; }; then
    rm -rf /tmp/velo_test_android
    $VELOC build examples/taskflow.velo --target android -o /tmp/velo_test_android >/dev/null
    test -f /tmp/velo_test_android/taskflow.apk
    APK_SZ=$(wc -c < /tmp/velo_test_android/taskflow.apk)
    test "$APK_SZ" -lt 102400
    unzip -t -q /tmp/velo_test_android/taskflow.apk
    rm -rf /tmp/velo_test_android
else
    echo "  SKIP Android APK build (Android SDK / javac not configured)"
fi

echo "[10/15] Testing signed iOS .app build..."
if [ "$(uname -s)" = "Darwin" ] && { [ -n "${VELO_IOS_TEAM:-${DEVELOPMENT_TEAM:-}}" ]; } && command -v xcodegen >/dev/null 2>&1; then
    rm -rf /tmp/velo_test_ios
    $VELOC build examples/neon_dodge_3d.velo --target ios -o /tmp/velo_test_ios >/dev/null
    test -d /tmp/velo_test_ios/neon_dodge_3d.app
    codesign --verify --deep --strict /tmp/velo_test_ios/neon_dodge_3d.app
    rm -rf /tmp/velo_test_ios
else
    echo "  SKIP signed iOS build (set VELO_IOS_TEAM on macOS with xcodegen to test)"
fi

echo "[11/15] Running Velo security regression suite..."
SEC_OUT="$($VELOC run tests/security/sec_fmt_and_oob.velo --headless --frames 2)"
echo "$SEC_OUT"
echo "$SEC_OUT" | grep -q "SEC_FMT_OOB_OK lo=42 hi=88"

rm -rf /tmp/velo_test_sec_xss
$VELOC build tests/security/sec_xss.velo --target web -o /tmp/velo_test_sec_xss >/dev/null
if grep -q "</script><script>" /tmp/velo_test_sec_xss/index.html; then
    echo "FAIL: unescaped </script><script> found in Web output!"
    exit 1
fi
python3 -c "import re, subprocess, tempfile, os; h=open('/tmp/velo_test_sec_xss/index.html').read(); s=re.findall(r'<script>(.*?)</script>', h, re.S)[0]; f=tempfile.NamedTemporaryFile(suffix='.js',mode='w',delete=False); f.write(s); f.close(); subprocess.run(['node','--check',f.name], check=True); os.unlink(f.name)"
rm -rf /tmp/velo_test_sec_xss

rm -f /tmp/vl_pwned
if $VELOC build tests/security/sec_cmdi.velo --target android -o /tmp/velo_test_sec_cmdi >/dev/null 2>&1; then
    echo "FAIL: malicious bundle id unexpectedly accepted!"
    exit 1
fi
test ! -e /tmp/vl_pwned
rm -rf /tmp/velo_test_sec_cmdi

cp examples/taskflow.velo '/tmp/vl_fn_pwn$(touch pwned).velo'
rm -rf /tmp/velo_test_sec_fn "$(pwd)/pwned" pwned /tmp/pwned
if [ "$(uname -s)" = "Darwin" ]; then
    $VELOC build '/tmp/vl_fn_pwn$(touch pwned).velo' --target macos -o /tmp/velo_test_sec_fn >/dev/null
else
    $VELOC build '/tmp/vl_fn_pwn$(touch pwned).velo' --target web -o /tmp/velo_test_sec_fn >/dev/null
fi
test ! -e "$(pwd)/pwned" && test ! -e pwned
rm -rf /tmp/velo_test_sec_fn '/tmp/vl_fn_pwn$(touch pwned).velo'

python3 - <<'PY'
import pathlib
pathlib.Path('/tmp/vl_deep_paren.velo').write_text('app "D" { id: "com.velo.d", width: 320, height: 240, target_fps: 60 }\non init { let x = ' + '(' * 300 + '1' + ')' * 300 + ' }\n')
pathlib.Path('/tmp/vl_deep_unary.velo').write_text('app "D" { id: "com.velo.d", width: 320, height: 240, target_fps: 60 }\non init { let x = ' + '-' * 300 + '1 }\n')
PY
if $VELOC check /tmp/vl_deep_paren.velo >/dev/null 2>&1; then echo "FAIL: deep parens accepted"; exit 1; fi
if $VELOC check /tmp/vl_deep_unary.velo >/dev/null 2>&1; then echo "FAIL: deep unary accepted"; exit 1; fi
rm -f /tmp/vl_deep_paren.velo /tmp/vl_deep_unary.velo

$VELOC emit app/log_cutter.velo -o /tmp/velo_app_gen.h >/dev/null
python3 -c "import pathlib; pathlib.Path('/tmp/vl_glb_chk.c').write_text('#include \"velo_app_gen.h\"\n#include \"cJSON.h\"\n#include \"velo_glb.h\"\nint main(void){return 0;}\n')"
cc -fsyntax-only -Wall -Wextra -std=c11 -I/tmp -Iruntime /tmp/vl_glb_chk.c
rm -f /tmp/velo_app_gen.h /tmp/vl_glb_chk.c

echo "[12/15] Running AddressSanitizer + UndefinedBehaviorSanitizer checks on veloc and generated C11..."
cc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -std=c11 -Icompiler \
    compiler/velo_lexer.c compiler/velo_parser.c compiler/velo_sema.c \
    compiler/velo_codegen_c.c compiler/velo_codegen_js.c \
    compiler/velo_legacy.c compiler/velo_cli.c compiler/velo_mesh.c runtime/cJSON.c -lm -o /tmp/veloc_asan
/tmp/veloc_asan check tests/test_lang.velo
/tmp/veloc_asan emit app/log_cutter.velo -o /tmp/vl_asan_leg.h
/tmp/veloc_asan emit tests/test_lang.velo -o /tmp/vl_user_app_asan.h
/tmp/veloc_asan emit tests/security/sec_fmt_and_oob.velo -o /tmp/vl_sec_app_asan.h
python3 - <<'PY'
import pathlib
pathlib.Path('/tmp/vl_hd_asan.c').write_text(
    '#define VELO_HEADLESS 1\n#include "vl_user_app_asan.h"\n'
    'int main(void){ VlUiCtx ui; vl_app_init(); for(int f=0;f<5;f++){ vl_scene_begin_frame(); vl_app_update(1.0f/60.0f); vl_app_draw3d(); vl_app_build_ui(&ui); } return 0; }\n'
)
pathlib.Path('/tmp/vl_hd_sec_asan.c').write_text(
    '#define VELO_HEADLESS 1\n#include "vl_sec_app_asan.h"\n'
    'int main(void){ VlUiCtx ui; vl_app_init(); vl_scene_begin_frame(); vl_app_update(1.0f/60.0f); vl_app_build_ui(&ui); return 0; }\n'
)
PY
cc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -std=c11 -I/tmp -Iruntime /tmp/vl_hd_asan.c -lm -o /tmp/vl_hd_asan_bin
cc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -std=c11 -I/tmp -Iruntime /tmp/vl_hd_sec_asan.c -lm -o /tmp/vl_hd_sec_asan_bin
/tmp/vl_hd_asan_bin >/dev/null
/tmp/vl_hd_sec_asan_bin >/dev/null
rm -f /tmp/vl_asan_leg.h /tmp/vl_user_app_asan.h /tmp/vl_sec_app_asan.h /tmp/vl_hd_asan.c /tmp/vl_hd_sec_asan.c /tmp/vl_hd_asan_bin /tmp/vl_hd_sec_asan_bin

echo "[13/15] Running C11-vs-JS differential equivalence test..."
$VELOC check tests/test_differential.velo
rm -rf /tmp/velo_diff_web
$VELOC build tests/test_differential.velo --target web -o /tmp/velo_diff_web >/dev/null
$VELOC run tests/test_differential.velo --headless --frames 5 | grep '^\[VELO\] DIFF:' > /tmp/velo_diff_c.txt
node tests/run_js_diff.mjs /tmp/velo_diff_web/index.html 5 > /tmp/velo_diff_js.txt
test -s /tmp/velo_diff_c.txt
diff -u /tmp/velo_diff_c.txt /tmp/velo_diff_js.txt
rm -rf /tmp/velo_diff_web /tmp/velo_diff_c.txt /tmp/velo_diff_js.txt

VELO_ROOT="$PWD" TEST_VELOC=/tmp/veloc_asan python3 tests/test_targets.py
bash benchmarks/compare.sh

echo "[14/15] Running negative diagnostics suite (tests/neg/*.velo) under ASan+UBSan..."
NEG_CNT=0
for neg in tests/neg/*.velo; do
    NEG_CNT=$((NEG_CNT + 1))
    if /tmp/veloc_asan check "$neg" >/dev/null 2>&1; then
        echo "FAIL: negative test $neg unexpectedly passed veloc check!"
        exit 1
    fi
done
test "$NEG_CNT" -ge 8

echo "[15/15] Running compiler fuzzer (300 cases) & sanitized runtime/GLB unit suite..."
python3 tests/fuzz_velo.py /tmp/veloc_asan .
$VELOC emit app/log_cutter.velo -o gen/velo_app_gen.h >/dev/null
cc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -std=c11 \
    -Igen -Iruntime -c tests/test_runtime_unit.c -o /tmp/vl_rt_unit.o
cc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wno-deprecated-declarations -std=c11 \
    -c runtime/cJSON.c -o /tmp/vl_cjson_asan.o
cc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer /tmp/vl_rt_unit.o /tmp/vl_cjson_asan.o -lm -o /tmp/vl_rt_unit
/tmp/vl_rt_unit
rm -f /tmp/veloc_asan /tmp/vl_rt_unit /tmp/vl_rt_unit.o /tmp/vl_cjson_asan.o gen/velo_app_gen.h

echo "ALL 15 VELO TEST SUITES PASSED!"
