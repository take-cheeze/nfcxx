// The assets of the in-browser compile (inbrowser.js) from this checkout's builds: the front end
// (PATHB_EMSCRIPTEN=1 scripts/setup-pathb.sh: build/pathb-wasm), the two scripts built by mrbbc
// (scripts/setup-mrbbc-wasm.rb: build/mrbbc-wasm), EDG's base directory and the GNU version. load() gives them as inbrowser.js's
// makeCompiler takes them (under node); write(dir) writes them as the page loads them (build-static.cjs).
const fs = require("fs");
const path = require("path");
const { execFileSync } = require("child_process");

const root = path.resolve(__dirname, "..", "..");
const files = {
  cpfeJs: path.join(root, "build", "pathb-wasm", "cmake", "bin", "cpfe.js"),
  cpfeWasm: path.join(root, "build", "pathb-wasm", "cmake", "bin", "cpfe.wasm"),
  llvmJs: path.join(root, "build", "mrbbc-wasm", "llvm-to-pathb.js"),
  llvmWasm: path.join(root, "build", "mrbbc-wasm", "llvm-to-pathb.wasm"),
  emitJs: path.join(root, "build", "mrbbc-wasm", "pathb-wasm-emit.js"),
  emitWasm: path.join(root, "build", "mrbbc-wasm", "pathb-wasm-emit.wasm"),
  base: path.join(root, "build", "pathb-wasm", "edg-base"),
};

// Every tool is built.
function available() {
  return ["cpfeJs", "cpfeWasm", "llvmJs", "llvmWasm", "emitJs", "emitWasm", "base"].every((k) => fs.existsSync(files[k]));
}

// EDG's base directory as { relative path: text } (symbolic links followed).
function baseFiles(dir = files.base, rel = "", out = {}) {
  for (const n of fs.readdirSync(dir).sort()) {
    const p = path.join(dir, n), st = fs.statSync(p);
    if (st.isDirectory()) baseFiles(p, rel + n + "/", out);
    else if (st.isFile()) out[rel + n] = fs.readFileSync(p, "utf8");
  }
  return out;
}

// The GNU version the server's front end runs with (scripts/pathb-dump.rb, scripts/host-sys.rb).
function gnuVersion() {
  return execFileSync("ruby", [`${root}/scripts/host-sys.rb`, "host_gnu_version"], { encoding: "utf8" }).trim();
}

function load() {
  return {
    cpfe: { factory: require(files.cpfeJs), module: new WebAssembly.Module(fs.readFileSync(files.cpfeWasm)) },
    llvmToPathb: { factory: require(files.llvmJs), module: new WebAssembly.Module(fs.readFileSync(files.llvmWasm)) },
    emitter: { factory: require(files.emitJs), module: new WebAssembly.Module(fs.readFileSync(files.emitWasm)) },
    base: baseFiles(),
    gnuVersion: gnuVersion(),
  };
}

// Writes the assets into dir (inbrowser/ of the site). Returns the total size in bytes.
function write(dir) {
  fs.mkdirSync(dir, { recursive: true });
  const copy = { "cpfe.js": files.cpfeJs, "cpfe.wasm": files.cpfeWasm, "llvm-to-pathb.js": files.llvmJs,
    "llvm-to-pathb.wasm": files.llvmWasm, "pathb-wasm-emit.js": files.emitJs, "pathb-wasm-emit.wasm": files.emitWasm };
  for (const n of Object.keys(copy)) fs.copyFileSync(copy[n], path.join(dir, n));
  fs.writeFileSync(path.join(dir, "base.json"), JSON.stringify(baseFiles()));
  fs.writeFileSync(path.join(dir, "manifest.json"), JSON.stringify({ gnuVersion: gnuVersion() }) + "\n");
  return fs.readdirSync(dir).reduce((n, f) => n + fs.statSync(path.join(dir, f)).size, 0);
}

module.exports = { available, load, write, files };
