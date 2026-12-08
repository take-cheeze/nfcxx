// Runs WGSL cases (case_*.js, written by tests/uop/test_wgsl.cpp) in Playwright's Chromium and compares each with the
// interpreter (runner.js). Without a GPU, Chromium's WebGPU runs on SwiftShader, so this works on a CI runner. Prints one
// line per case; the exit status is 1 if any case fails, 2 if there is no WebGPU adapter.
//
//   node tests/uop/wgsl/run_playwright.cjs CASE.js...     (--probe: exit 0 when a WebGPU adapter is available)
//
// NFCXX_PLAYWRIGHT: the playwright (or playwright-core) module; NFCXX_CHROMIUM: the browser. The same variables as
// tests/sycl/server.cjs, whose Chromium flags this uses.
const fs = require("fs");
const path = require("path");

function findPlaywright() {
  const cands = [process.env.NFCXX_PLAYWRIGHT, "playwright", "playwright-core", "/opt/node-tools/node_modules/playwright",
    "/usr/lib/node_modules/playwright", "/opt/node22/lib/node_modules/playwright"].filter(Boolean);
  for (const c of cands) { try { return require(c); } catch (e) { /* next */ } }
  throw new Error("cannot find the playwright module (set NFCXX_PLAYWRIGHT)");
}
function findChromium() {
  if (process.env.NFCXX_CHROMIUM) return process.env.NFCXX_CHROMIUM;
  const base = process.env.PLAYWRIGHT_BROWSERS_PATH || "/opt/pw-browsers";
  try {
    const dirs = fs.readdirSync(base).filter((d) => d.startsWith("chromium-")).sort().reverse();
    for (const d of dirs) {
      for (const sub of ["chrome-linux", "chrome-linux64"]) {
        const p = path.join(base, d, sub, "chrome");
        if (fs.existsSync(p)) return p;
      }
    }
  } catch (e) { /* none */ }
  return undefined;  // let playwright pick its own
}

(async () => {
  const probe = process.argv[2] === "--probe";
  const files = probe ? [] : process.argv.slice(2);
  const runner = fs.readFileSync(path.join(__dirname, "runner.js"), "utf8");
  const { chromium } = findPlaywright();
  const browser = await chromium.launch({ executablePath: findChromium(), args: ["--no-sandbox", "--enable-unsafe-webgpu",
    "--enable-features=Vulkan", "--use-webgpu-adapter=swiftshader", "--use-angle=swiftshader", "--ignore-gpu-blocklist",
    // Newer Chromium (build 1243 here) offers no SwiftShader adapter without these two.
    "--use-vulkan=swiftshader", "--enable-unsafe-swiftshader",
    ...(process.env.NFCXX_WEBGPU_ARGS ? process.env.NFCXX_WEBGPU_ARGS.split(" ") : [])] });
  const page = await browser.newPage();
  // A secure origin for navigator.gpu; the page itself is empty, the cases are evaluated in it.
  await page.route("**/*", (r) => r.fulfill({ body: "<html></html>", contentType: "text/html" }));
  await page.goto("http://localhost/");
  const ok = await page.evaluate(async () => !!(navigator.gpu && await navigator.gpu.requestAdapter()));
  if (probe || !ok) {
    process.stdout.write(ok ? "webgpu: yes\n" : "webgpu: no adapter\n");
    await browser.close();
    process.exit(ok ? 0 : 2);
  }
  await page.evaluate(runner + "\nwindow.runCase = runCase;");
  let fail = 0;
  for (const f of files) {
    const res = await page.evaluate(async (src) => {
      try {
        window.CASE = undefined;
        (0, eval)(src);
        return await window.runCase(window.CASE, navigator.gpu);
      } catch (e) {
        return "FAIL " + String(e && e.message ? e.message : e);
      }
    }, fs.readFileSync(f, "utf8"));
    const name = path.basename(f, ".js");
    if (res.startsWith("PASS")) process.stdout.write(`ok   uop/wgsl ${name} on WebGPU (chromium): ${res}\n`);
    else { process.stdout.write(`FAIL uop/wgsl ${name} on WebGPU (chromium): ${res}\n`); fail = 1; }
  }
  await browser.close();
  process.exit(fail);
})().catch((e) => { process.stderr.write(String(e && e.stack ? e.stack : e) + "\n"); process.exit(1); });
