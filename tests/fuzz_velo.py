#!/usr/bin/env python3
"""
Seeded compiler fuzzer for Velo (`veloc check`) running under ASan + UBSan.
Asserts 0 crashes (negative return codes / signals) and 0 sanitizer errors across
300 mutated and adversarial `.velo` inputs.
"""
import os
import random
import subprocess
import sys
import tempfile

SEED = 0xDEADBEEF
NUM_CASES = 300


def main() -> int:
    if len(sys.argv) < 2:
        print("usage: fuzz_velo.py <veloc_binary> [velo_root]", file=sys.stderr)
        return 2
    veloc = sys.argv[1]
    root = sys.argv[2] if len(sys.argv) > 2 else os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

    corpus_paths = [
        os.path.join(root, "tests", "test_lang.velo"),
        os.path.join(root, "examples", "taskflow.velo"),
        os.path.join(root, "examples", "neon_dodge_3d.velo"),
        os.path.join(root, "examples", "synth_calc.velo"),
        os.path.join(root, "app", "log_cutter.velo"),
        os.path.join(root, "tests", "security", "sec_fmt_and_oob.velo"),
        os.path.join(root, "tests", "security", "sec_xss.velo"),
    ]
    corpus = []
    for p in corpus_paths:
        if os.path.exists(p):
            corpus.append(open(p, "rb").read())
    assert corpus, "Empty corpus!"

    rng = random.Random(SEED)
    tokens = [
        b"app", b"state", b"fn", b"on", b"init", b"update", b"ui", b"struct", b"enum",
        b"let", b"mut", b"if", b"else", b"for", b"in", b"0..10", b"while", b"break",
        b"continue", b"return", b"vec3(", b"vec2(", b"rgb(", b"fmt(", b"row(", b"column(",
        b"button(", b"text(", b"slider(", b"toggle(", b"(", b")", b"{", b"}", b"[", b"]",
        b":", b";", b",", b"=", b"+", b"-", b"*", b"/", b"%", b"->", b"\"", b"'",
        b"\\n", b"#06d6a0", b"99999999999999999999", b"-2147483648", b"{:." * 10,
    ]

    with tempfile.NamedTemporaryFile(suffix=".velo", delete=False) as tf:
        tmp_path = tf.name

    crashes = 0
    try:
        for i in range(NUM_CASES):
            kind = i % 5
            if kind == 0:
                # Truncation + byte flips on a corpus file
                base = bytearray(rng.choice(corpus))
                if len(base) > 32:
                    cut = rng.randint(1, len(base))
                    base = base[:cut]
                for _ in range(rng.randint(1, 12)):
                    if base:
                        pos = rng.randrange(len(base))
                        base[pos] = rng.randint(0, 255)
                data = bytes(base)
            elif kind == 1:
                # Token soup inside valid header
                hdr = b'app "Fuzz" { id: "com.velo.fuzz", width: 640, height: 480, target_fps: 60 }\n'
                body = b" ".join(rng.choice(tokens) for _ in range(rng.randint(5, 80)))
                data = hdr + b"on init {\n" + body + b"\n}\n"
            elif kind == 2:
                # Splice two corpus files + deep nesting near boundary
                a = rng.choice(corpus)
                b = rng.choice(corpus)
                c1 = rng.randint(0, len(a))
                c2 = rng.randint(0, len(b))
                d = rng.randint(1, 150)
                nest = b"(" * d + b"1" + b")" * d
                data = a[:c1] + b"\n" + nest + b"\n" + b[c2:]
            elif kind == 3:
                # Unterminated / pathological comments, strings, escape sequences, nulls
                data = (
                    b'app "Fuzz\\"' + b"\\\"\\\\" * rng.randint(1, 20) +
                    b'" { id: "com.velo.fuzz", target_fps: 60 }\n'
                    b'on init {\n  let x = fmt("{}", ' + b"-" * rng.randint(1, 160) + b"1)\n}\n"
                )
                if rng.random() < 0.35:
                    pos = rng.randrange(max(1, len(data)))
                    data = data[:pos] + b"\x00" + data[pos:]
            else:
                # Random byte garbage
                data = bytes(rng.getrandbits(8) for _ in range(rng.randint(0, 512)))

            with open(tmp_path, "wb") as wf:
                wf.write(data)

            proc = subprocess.run(
                [veloc, "check", tmp_path],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                timeout=10,
            )
            err = proc.stderr.decode("utf-8", errors="replace")
            if proc.returncode < 0 or "AddressSanitizer" in err or "UndefinedBehaviorSanitizer" in err or "runtime error:" in err:
                print(f"FUZZ FAIL case={i} kind={kind} rc={proc.returncode}\nstderr:\n{err}", file=sys.stderr)
                crashes += 1
                break
    finally:
        if os.path.exists(tmp_path):
            os.unlink(tmp_path)

    if crashes:
        return 1
    print(f"VELO_FUZZ_OK cases={NUM_CASES} seed=0x{SEED:08X} crashes=0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
