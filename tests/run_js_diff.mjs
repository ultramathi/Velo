import fs from 'node:fs';
import vm from 'node:vm';

const htmlPath = process.argv[2];
const frames = Number(process.argv[3] || 5);
if (!htmlPath) {
  console.error('usage: node run_js_diff.mjs <index.html> [frames]');
  process.exit(2);
}

const html = fs.readFileSync(htmlPath, 'utf8');
const m = html.match(/<script>([\s\S]*?)<\/script>/);
if (!m) {
  console.error('No <script> block found in HTML');
  process.exit(2);
}

const kvMap = new Map();
const logs = [];
const sandbox = {
  TextEncoder,
  Math,
  Number,
  String,
  Boolean,
  Array,
  Object,
  Map,
  Float32Array,
  Uint16Array,
  parseInt,
  parseFloat,
  isNaN,
  isFinite,
  performance: globalThis.performance,
  localStorage: {
    getItem: (k) => (kvMap.has(k) ? kvMap.get(k) : null),
    setItem: (k, v) => kvMap.set(k, String(v)),
  },
  console: {
    log: (...args) => {
      const line = args.join(' ');
      if (line.startsWith('[VELO] DIFF:')) logs.push(line);
    },
    error: (...args) => console.error(...args),
  },
};

vm.runInNewContext(m[1] + '\nglobalThis.__vl = { vl_app_init, vl_app_update, vl_app_draw3d, vl_app_build_ui };', sandbox);
sandbox.__vl.vl_app_init();
for (let f = 0; f < frames; f++) {
  sandbox.__vl.vl_app_update(1.0 / 60.0);
  sandbox.__vl.vl_app_draw3d();
  sandbox.__vl.vl_app_build_ui();
}
for (const l of logs) process.stdout.write(l + '\n');
