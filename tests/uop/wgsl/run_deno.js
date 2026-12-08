// Runs WGSL cases (case_*.js, written by tests/uop/test_wgsl.cpp) on Deno's WebGPU (wgpu: Vulkan, GL or Metal) and compares
// each with the interpreter (runner.js). Prints one line per case; the exit status is 1 if any case fails.
//
//   deno run --unstable-webgpu --allow-read tests/uop/wgsl/run_deno.js CASE.js...
//
// On Linux a Nix-built deno may not find the system Vulkan loader: set LD_LIBRARY_PATH to its directory (run.sh does).
const here = new URL('.', import.meta.url);
(0, eval)(await Deno.readTextFile(new URL('runner.js', here)));

let fail = 0;
for (const path of Deno.args) {
  globalThis.window = {};
  (0, eval)(await Deno.readTextFile(path));
  let res;
  try {
    res = await runCase(globalThis.window.CASE, navigator.gpu);
  } catch (e) {
    res = 'FAIL ' + String(e && e.message ? e.message : e);
  }
  const name = path.replace(/^.*\//, '').replace(/\.js$/, '');
  if (res.startsWith('PASS')) console.log('ok   uop/wgsl ' + name + ' on WebGPU (deno): ' + res);
  else { console.log('FAIL uop/wgsl ' + name + ' on WebGPU (deno): ' + res); fail = 1; }
}
Deno.exit(fail);
