// Emscripten's getenv sees its own ENV, not node's: copy the variables the test programs read.
Module.preRun = (Module.preRun || []).concat([function () {
  for (const k of Object.keys(process.env)) if (k.startsWith('NFCAST_PY_')) ENV[k] = process.env[k];
}]);
