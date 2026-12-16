// Run against the standalone web build of examples/neon_dodge_3d.velo.
// The test uses WebKit's real WebGL2 context and an isolated storage profile.
import AppKit
import WebKit

let app = NSApplication.shared
let config = WKWebViewConfiguration()
config.websiteDataStore = .nonPersistent()
config.userContentController.addUserScript(WKUserScript(source: """
window.requestAnimationFrame = callback => { window.nextFrame = callback };
window.onerror = message => { window.failure = message };
""", injectionTime: .atDocumentStart, forMainFrameOnly: true))
let web = WKWebView(frame: NSRect(x: 0, y: 0, width: 320, height: 240), configuration: config)
guard CommandLine.arguments.count == 2 else {
    print("usage: swift tests/webgl_smoke.swift <neon_dodge_3d/index.html>"); exit(2)
}
let html = URL(fileURLWithPath: CommandLine.arguments[1])

let checks = """
(() => {
  if (window.failure) throw Error(window.failure);
  const gl = document.getElementById('vl-gl').getContext('webgl2');
  if (!gl) throw Error('WebGL2 unavailable');
  const draws = [], draw = gl.drawElementsInstanced.bind(gl);
  gl.drawElementsInstanced = (...args) => {
    draws.push(args[4]);
    return draw(...args);
  };
  function frame() {
    draws.length = 0;
    nextFrame(performance.now());
    const pixel = new Uint8Array(4);
    gl.readPixels(gl.drawingBufferWidth/2, gl.drawingBufferHeight/2, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, pixel);
    const error = gl.getError();
    if (error) throw Error('WebGL error ' + error);
    return pixel;
  }
  frame(); // Run the original scene, compiling both shaders.
  const v = vl_vec3, zero = v(0,0,0), black = vl_rgb(0,0,0), white = vl_rgb(1,1,1);
  const cylinder = VL_MESH_KINDS.indexOf('cylinder');
  vl_scene_clear(black);
  vl_scene_camera(v(0,4,0), zero, 45);
  const hit = vl_ray_plane_hit(innerWidth*.75,innerHeight*.5,0);
  if (!(hit.x > 0)) throw Error('Degenerate top-down camera ray');
  vl_scene_sun(v(0,6,0), zero, black, 8);
  vl_scene_fill(v(0,1,0), black);
  vl_scene_ambient(black);
  // Only the last instance is in view. Looking down the cylinder tests its cap.
  vl_app_draw3d = () => {
    for (let i=0; i<33; i++)
      vl_draw_mesh(cylinder, v(32-i,0,0), zero, v(.8,.15,.8), i===32 ? white : black);
  };
  if (frame()[0] > 2) throw Error('Unlit scene should be black');
  if (draws.join() !== '32,1,32,1') throw Error('Unexpected batches: '+draws);
  vl_scene_ambient(vl_rgb(.4,0,0));
  vl_scene_fill(v(0,1,0), vl_rgb(0,1,0));
  vl_scene_sun(v(0,6,0), zero, vl_rgb(0,0,1), 8);
  const [r,g,b] = frame();
  if (Math.min(r,g,b) < 80) throw Error('Missing ambient, fill, sun or cap: '+[r,g,b]);
  // A cube off the camera axis casts its shadow onto the center of the floor.
  vl_scene_ambient(black);
  vl_scene_fill(v(0,1,0), black);
  vl_scene_sun(v(6,6,0), zero, white, 8);
  let caster = false;
  vl_app_draw3d = () => {
    vl_draw_mesh(VL_MESH_KINDS.indexOf('plane'), zero, zero, v(5,1,5), white);
    if (caster) vl_draw_mesh(VL_MESH_KINDS.indexOf('cube'), v(1,1,0), zero, v(.6,.6,.6), white);
  };
  const lit = frame()[0];
  caster = true;
  const shaded = frame()[0];
  if (lit - shaded < 60) throw Error('Expected a cast shadow: '+[lit,shaded]);
  vl_app_draw3d = () => {};
  if (frame()[0] || draws.length) throw Error('Empty frame retained geometry');
  return 'WebGL2 lighting, shadows, cylinder caps and instance boundaries passed';
})()
"""

final class Runner: NSObject, WKNavigationDelegate {
    func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
        webView.evaluateJavaScript(checks) { result, error in
            if let error = error { print(error); exit(1) }
            print(result ?? ""); exit(0)
        }
    }
}
let runner = Runner()
web.navigationDelegate = runner
web.loadFileURL(html, allowingReadAccessTo: html.deletingLastPathComponent())
DispatchQueue.main.asyncAfter(deadline: .now() + 30) { print("WebGL smoke test timed out"); exit(1) }
app.run()
