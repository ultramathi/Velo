"""Compile the same fixtures for native and web, including a generated GLB."""
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
VELOC = Path(os.environ.get("TEST_VELOC", ROOT / "bin/veloc")).resolve()
APP = 'app "Regression" { id: "org.velo.regression", assets: "models" }\n'


def run(*cmd, error=None, env=None):
    result = subprocess.run(cmd, text=True, capture_output=True, env=env, timeout=45)
    assert "AddressSanitizer" not in result.stderr and "runtime error:" not in result.stderr, result.stderr
    if error is None:
        assert result.returncode == 0, (cmd, result.stderr)
    else:
        assert result.returncode != 0 and error in result.stderr, (cmd, result)
    return result


def parity(body, expected=None, error=None, warning=None):
    Path("probe.velo").write_text(APP + body, encoding="utf-8")
    for target in ("cli", "web"):
        run(VELOC, "build", "probe.velo", "--target", target, "-o", target)
    native = run("./cli/probe", error=error)
    web = run("node", ROOT / "tests/run_js_diff.mjs", "web/index.html", "1", error=error)
    for result in (native, web):
        if expected:
            assert result.stdout.strip() == "[VELO] DIFF:" + expected, result.stdout
        if warning:
            assert warning in result.stderr, result.stderr


def strings():
    parity('''
on init {
    let s = "தமிழ்"
    let emoji = "😀"
    log_info(fmt("DIFF:{} {} {} {} {} {} {}", str_len(s), str_byte(s, 0),
                 str_len(emoji), str_byte(emoji, 3), str_byte(emoji, 4),
                 str_levenshtein(emoji, ""), str_levenshtein(s, "")))
}''', '15 224 4 128 0 4 15')
    for n in (255, 256, 300, 511, 512):
        body = '''
on init {
    let a = "AAA"
    let b = "BBB"
    let c = str_concat(a, b)
    let d = fmt("{}{}", a, b)
    let e = a + b
    log_info(fmt("DIFF:{} {} {}", str_len(c), str_len(d), str_len(e)))
}'''.replace("AAA", "x" * (n // 2)).replace("BBB", "y" * (n - n // 2))
        parity(body, ' '.join([str(n if n < 512 else 0)] * 3),
               warning="exceeds 511 UTF-8 bytes" if n == 512 else None)
    parity('on init { log_info(fmt("DIFF:{}", str_levenshtein("' + 'a'*511 +
           '", "' + 'b'*511 + '"))) }', '511')


def bounds():
    for index in (-1, 2):
        for statement in ('a[i] = 91', 'log_info(fmt("DIFF:{}", a[i]))'):
            parity('state { a: [int; 2], }\non init {\n let i = %d\n %s\n}' % (index, statement),
                   error=f"array index {index} out of bounds for length 2")


def triangle(bad_index=False, bad_view=False, indexed=True):
    # Interleaved positions with four bytes of padding per vertex.
    blob = struct.pack("<3fI3fI3fI", 0,0,0,0, 2,0,0,0, 0,3,0,0)
    blob += struct.pack("<4H", 0, 1, 3 if bad_index else 2, 0)
    primitive = {"attributes": {"POSITION": 0}}
    if indexed:
        primitive["indices"] = 1
    doc = {"asset": {"version": "2.0"}, "buffers": [{"byteLength": len(blob)}],
           "bufferViews": [{"buffer": 0, "byteLength": 40 if bad_view else 48, "byteStride": 16},
                           {"buffer": 0, "byteOffset": 48, "byteLength": 6}],
           "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3",
                          "min": [0,0,0], "max": [2,3,0]},
                         {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}],
           "meshes": [{"primitives": [primitive]}]}
    data = json.dumps(doc).encode()
    data += b" " * (-len(data) % 4)
    return (struct.pack("<4sIII4s", b"glTF", 2, 28 + len(data) + len(blob), len(data), b"JSON")
            + data + struct.pack("<I4s", len(blob), b"BIN\0") + blob)


def geometry():
    path = Path("project/models/sample.glb")
    path.parent.mkdir(parents=True)
    app = Path("project/model.velo")
    app.write_text(APP + 'mesh box = primitive("cube")\nmesh test = glb("sample.glb")\n')
    run(VELOC, "check", app, error="cannot import GLB")
    for data in [triangle()[:-1], triangle(bad_index=True), triangle(bad_view=True),
                 b"glTF"+bytes(24)]:
        path.write_bytes(data)
        run(VELOC, "check", app, error="cannot import GLB")
    for indexed in (True, False):
        path.write_bytes(triangle(indexed=indexed))
        run(VELOC, "emit", app, "-o", "model.h")
        run(VELOC, "build", app, "--target", "web", "-o", "web")
        path.unlink()  # both artifacts must contain the data
        Path("mesh.c").write_text('''
#define VELO_HEADLESS 1
#include "model.h"
#include "vl_meshes.h"
#include <assert.h>
int main(void) {
    VlMeshBank bank;
    vl_build_mesh_bank(&bank, VL_MESH_SPECS, VL_MESH_COUNT);
    VlMeshRange r = bank.ranges[VL_MESH_test];
    assert(r.index_count == 3 && r.index_offset == 36);
    uint32_t *idx = bank.indices + r.index_offset;
    assert(idx[0] == 24 && idx[1] == 25 && idx[2] == 26);
    assert(bank.verts[idx[1]].pos[0] == 2 && bank.verts[idx[2]].pos[1] == 3);
    assert(bank.verts[idx[0]].norm[2] == 1);
    vl_free_mesh_bank(&bank);
}
''')
        run(os.getenv("CC", "cc"), "-std=c11", "-I", ROOT / "runtime", "mesh.c", "-lm", "-o", "mesh")
        run("./mesh")
        run("node", "-e", r"""
const html = require('fs').readFileSync('web/index.html','utf8');
const js = html.match(/<script>([\s\S]*?)<\/script>/)[1];
const mesh = require('vm').runInNewContext(js+'\nVL_MESH_KINDS[1]', {TextEncoder,performance});
require('assert').deepStrictEqual(Array.from(mesh.i),[0,1,2]);
require('assert').deepStrictEqual(Array.from(mesh.v),[0,0,0,0,0,1,2,0,0,0,0,1,0,3,0,0,0,1]);
""")


def tools():
    Path("host.velo").write_text(APP + 'on init { log_info("hi") }')
    env = dict(os.environ, ANDROID_HOME="/missing/sdk", ANDROID_NDK_HOME="/missing/ndk")
    run(VELOC, "build", "host.velo", "--target", "android", error="/missing/ndk/shader-tools/", env=env)
    run(VELOC, "build", "host.velo", "--target", "cli", error="missing-cc",
        env=dict(env, CC="missing-cc"))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        os.chdir(work)
        strings()
        bounds()
        geometry()
        tools()
    print("Native and web strings, bounds, embedded GLB and tool discovery passed")
