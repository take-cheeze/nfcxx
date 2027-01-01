// Spike loader (CommonJS + ESM) for nfcast-js, over host natives: __readFile, __kind, __bridgeLoad.
(function () {
  var cache = Object.create(null);     // CommonJS: file -> Module
  var esmCache = Object.create(null);  // ESM files loaded through __bridgeLoad: file -> namespace
  var cjsExports = globalThis.__cjsExports = Object.create(null);
  var env = JSON.parse(__env());
  globalThis.global = globalThis;

  // ---- built-in modules (spike subset) ----
  var path = {
    sep: '/', delimiter: ':',
    normalize: function (p) {
      if (p === '') return '.';
      var abs = p.charAt(0) === '/', trail = p.charAt(p.length - 1) === '/', parts = [];
      p.split('/').forEach(function (s) {
        if (s === '' || s === '.') return;
        if (s === '..') { if (parts.length && parts[parts.length - 1] !== '..') parts.pop(); else if (!abs) parts.push('..'); }
        else parts.push(s);
      });
      var r = parts.join('/');
      if (!r && !abs) r = '.';
      if (r && trail) r += '/';
      return (abs ? '/' : '') + r;
    },
    join: function () {
      var a = [];
      for (var i = 0; i < arguments.length; i++) if (arguments[i] !== '') a.push(arguments[i]);
      return a.length ? path.normalize(a.join('/')) : '.';
    },
    isAbsolute: function (p) { return p.charAt(0) === '/'; },
    resolve: function () {
      var r = '';
      for (var i = arguments.length - 1; i >= 0 && r.charAt(0) !== '/'; i--) {
        var s = arguments[i]; if (s) r = s + (r ? '/' + r : '');
      }
      if (r.charAt(0) !== '/') r = __cwd() + (r ? '/' + r : '');
      var n = path.normalize(r);
      return n.length > 1 && n.charAt(n.length - 1) === '/' ? n.slice(0, -1) : n;
    },
    dirname: function (p) {
      if (p === '') return '.';
      var s = p.replace(/\/+$/, ''); if (s === '') return '/';
      var i = s.lastIndexOf('/'); if (i < 0) return '.'; if (i === 0) return '/';
      return s.slice(0, i);
    },
    basename: function (p, ext) {
      var s = p.replace(/\/+$/, ''); var b = s.slice(s.lastIndexOf('/') + 1);
      if (ext && b.length > ext.length && b.slice(-ext.length) === ext) b = b.slice(0, -ext.length);
      return b;
    },
    extname: function (p) { var b = path.basename(p); var i = b.lastIndexOf('.'); return i <= 0 ? '' : b.slice(i); },
    relative: function (from, to) {
      var f = path.resolve(from).split('/').filter(Boolean), t = path.resolve(to).split('/').filter(Boolean), i = 0;
      while (i < f.length && i < t.length && f[i] === t[i]) i++;
      var up = []; for (var k = i; k < f.length; k++) up.push('..');
      return up.concat(t.slice(i)).join('/');
    },
    parse: function (p) {
      var base = path.basename(p), ext = path.extname(p), dir = path.dirname(p);
      if (dir === '.' && p.indexOf('/') < 0) dir = '';
      return { root: p.charAt(0) === '/' ? '/' : '', dir: dir, base: base, ext: ext, name: ext ? base.slice(0, -ext.length) : base };
    },
    format: function (o) {
      var base = o.base || ((o.name || '') + (o.ext || ''));
      var dir = o.dir || o.root || '';
      return dir ? (dir === o.root ? dir + base : dir + '/' + base) : base;
    },
    toNamespacedPath: function (p) { return p; }
  };
  path.posix = path; path.win32 = path;

  function EventEmitter() { EventEmitter.init.call(this); }
  EventEmitter.init = function () {
    if (!this._events || this._events === Object.getPrototypeOf(this)._events) this._events = Object.create(null);
    this._maxListeners = this._maxListeners || undefined;
  };
  EventEmitter.defaultMaxListeners = 10;
  function addListener(target, type, listener, prepend) {
    if (typeof listener !== 'function') throw new TypeError('The "listener" argument must be of type function');
    if (!target._events) target._events = Object.create(null);
    if (target._events.newListener !== undefined) target.emit('newListener', type, listener.listener ? listener.listener : listener);
    var list = target._events[type];
    if (list === undefined) target._events[type] = listener;
    else if (typeof list === 'function') target._events[type] = prepend ? [listener, list] : [list, listener];
    else if (prepend) list.unshift(listener);
    else list.push(listener);
    return target;
  }
  EventEmitter.prototype.on = EventEmitter.prototype.addListener = function (t, l) { return addListener(this, t, l, false); };
  EventEmitter.prototype.prependListener = function (t, l) { return addListener(this, t, l, true); };
  function onceWrap(self, t, l) {
    var fired = false;
    function w() { if (fired) return undefined; fired = true; self.removeListener(t, w); return l.apply(self, arguments); }
    w.listener = l; return w;
  }
  EventEmitter.prototype.once = function (t, l) { return this.on(t, onceWrap(this, t, l)); };
  EventEmitter.prototype.prependOnceListener = function (t, l) { return this.prependListener(t, onceWrap(this, t, l)); };
  EventEmitter.prototype.removeListener = EventEmitter.prototype.off = function (t, l) {
    var ev = this._events; if (!ev || ev[t] === undefined) return this;
    var list = ev[t];
    if (list === l || list.listener === l) {
      delete ev[t]; if (ev.removeListener) this.emit('removeListener', t, l);
    } else if (typeof list !== 'function') {
      for (var i = list.length - 1; i >= 0; i--) {
        if (list[i] === l || list[i].listener === l) {
          list.splice(i, 1); if (list.length === 1) ev[t] = list[0];
          if (ev.removeListener) this.emit('removeListener', t, l);
          break;
        }
      }
    }
    return this;
  };
  EventEmitter.prototype.removeAllListeners = function (t) {
    if (!this._events) return this;
    if (t === undefined) this._events = Object.create(null); else delete this._events[t];
    return this;
  };
  EventEmitter.prototype.emit = function (t) {
    var args = Array.prototype.slice.call(arguments, 1), ev = this._events;
    if (t === 'error' && (!ev || ev.error === undefined)) {
      var er = args[0];
      if (er instanceof Error) throw er;
      throw new Error('Unhandled error. (' + er + ')');
    }
    if (!ev) return false;
    var h = ev[t]; if (h === undefined) return false;
    if (typeof h === 'function') h.apply(this, args);
    else { var cp = h.slice(); for (var i = 0; i < cp.length; i++) cp[i].apply(this, args); }
    return true;
  };
  EventEmitter.prototype.rawListeners = function (t) {
    var h = this._events && this._events[t]; if (h === undefined) return [];
    return typeof h === 'function' ? [h] : h.slice();
  };
  EventEmitter.prototype.listeners = function (t) {
    return this.rawListeners(t).map(function (f) { return f.listener || f; });
  };
  EventEmitter.prototype.listenerCount = function (t) { return this.rawListeners(t).length; };
  EventEmitter.prototype.eventNames = function () { return this._events ? Reflect.ownKeys(this._events) : []; };
  EventEmitter.prototype.setMaxListeners = function (n) { this._maxListeners = n; return this; };
  EventEmitter.prototype.getMaxListeners = function () { return this._maxListeners === undefined ? EventEmitter.defaultMaxListeners : this._maxListeners; };
  EventEmitter.EventEmitter = EventEmitter;

  var processObj = globalThis.process = {
    env: env, argv: ['nfcast', 'entry'], platform: 'linux', version: 'v22.0.0', versions: { node: '22.0.0' },
    cwd: function () { return __cwd(); },
    nextTick: function (f) { var a = Array.prototype.slice.call(arguments, 1); queueMicrotask(function () { f.apply(null, a); }); },
    exit: function () {}, stdout: { write: function (s) { console.log(String(s).replace(/\n$/, '')); return true; } }
  };
  var builtinTable = globalThis.__builtinModules = {
    path: path, events: EventEmitter, process: processObj
  };
  function builtinOf(spec) {
    var n = spec.indexOf('node:') === 0 ? spec.slice(5) : spec;
    return builtinTable[n] !== undefined ? n : null;
  }

  // ---- resolution ----
  function dirname(p) { var i = p.lastIndexOf('/'); return i <= 0 ? '/' : p.slice(0, i); }
  function normalize(p) { return path.normalize(p); }
  function pick(t, conds) {
    if (typeof t === 'string') return t;
    if (Array.isArray(t)) { for (var j = 0; j < t.length; j++) { var rj = pick(t[j], conds); if (rj) return rj; } return null; }
    if (t && typeof t === 'object' && !Array.isArray(t)) {
      var keys = Object.keys(t);
      for (var i = 0; i < keys.length; i++) {
        if (conds.indexOf(keys[i]) >= 0) { var r = pick(t[keys[i]], conds); if (r) return r; }
      }
    }
    return null;
  }
  function resolveFile(base) {
    var cands = [base, base + '.js', base + '.json', base + '/index.js', base + '/index.json'];
    for (var i = 0; i < cands.length; i++) {
      if (__kind(cands[i]) === 'file') return { file: cands[i], src: __readFile(cands[i]) };
    }
    return null;
  }
  function resolveDirOrFile(base, conds) {
    var f = resolveFile(base);
    if (f) return f;
    if (__kind(base) === 'dir') {
      var pj = __readFile(base + '/package.json');
      if (pj !== undefined) {
        var main = JSON.parse(pj).main;
        if (main) { var r = resolveFile(normalize(base + '/' + main)) || resolveDirOrFile(normalize(base + '/' + main), conds); if (r) return r; }
      }
    }
    return null;
  }
  // A bare specifier from DIR: package exports (by CONDS) or main, searched up node_modules.
  function resolveBare(dir, spec, conds) {
    var parts = spec.split('/'), n = spec.charAt(0) === '@' ? 2 : 1;
    var name = parts.slice(0, n).join('/'), sub = parts.slice(n).join('/');
    for (var d = dir; ; d = dirname(d)) {
      var pkgDir = normalize(d + '/node_modules/' + name);
      if (__kind(pkgDir) === 'dir') {
        var pj = __readFile(pkgDir + '/package.json');
        var meta = pj !== undefined ? JSON.parse(pj) : {};
        if (meta.exports !== undefined) {
          var ex = meta.exports, keyed = typeof ex === 'object' && ex !== null && Object.keys(ex).some(function (k) { return k.charAt(0) === '.'; });
          var key = sub ? './' + sub : '.', target = null;
          if (!keyed) { if (key === '.') target = pick(ex, conds); }
          else if (ex[key] !== undefined) target = pick(ex[key], conds);
          if (!target) throw new Error("Package subpath '" + key + "' is not defined by \"exports\" in " + pkgDir + '/package.json');
          var tf = normalize(pkgDir + '/' + target);
          if (__kind(tf) !== 'file') throw new Error('Cannot find module ' + tf);
          return { file: tf, src: __readFile(tf) };
        }
        var r = resolveDirOrFile(normalize(pkgDir + (sub ? '/' + sub : '')), conds);
        if (r) return r;
      }
      if (d === '/') break;
    }
    return null;
  }

  // ---- CommonJS ----
  var CJS_CONDS = ['require', 'node', 'default'], ESM_CONDS = ['import', 'node', 'default'];
  function Module(file) { this.id = file; this.filename = file; this.exports = {}; this.loaded = false; }
  function isESM(src) {
    try { new Function(src); return false; }
    catch (e) { return /import|export/.test(String(e && e.message)) && !/^Unexpected end|Unexpected token '\}'|Invalid or unexpected/.test(String(e.message)); }
  }
  function loadESM(file) {
    if (esmCache[file] === undefined) {
      __bridgeLoad(file);
      esmCache[file] = globalThis.__esmLast;
    }
    return esmCache[file];
  }
  function load(file, src) {
    if (cache[file]) return cache[file].exports;
    if (/\.json$/.test(file)) { var j = new Module(file); cache[file] = j; j.exports = JSON.parse(src); return j.exports; }
    if (isESM(src)) return loadESM(file);
    var m = new Module(file); cache[file] = m;
    var dir = dirname(file);
    var fn = new Function('exports', 'require', 'module', '__filename', '__dirname', src);
    fn.call(m.exports, m.exports, makeRequire(dir), m, file, dir);
    m.loaded = true;
    return m.exports;
  }
  function makeRequire(dir) {
    var req = function (spec) { return requireFrom(dir, spec); };
    req.cache = cache;
    req.resolve = function (spec) {
      if (builtinOf(spec) !== null) return spec;
      var r;
      if (spec.charAt(0) === '.' || spec.charAt(0) === '/') {
        var base = normalize(spec.charAt(0) === '/' ? spec : dir + '/' + spec);
        r = resolveFile(base) || resolveDirOrFile(base, CJS_CONDS);
      } else {
        r = resolveBare(dir, spec, CJS_CONDS);
      }
      if (!r) { var e = new Error("Cannot find module '" + spec + "'"); e.code = "MODULE_NOT_FOUND"; throw e; }
      return r.file;
    };
    return req;
  }
  function requireFrom(dir, spec) {
    var b = builtinOf(spec);
    if (b !== null) return builtinTable[b];
    if (spec.charAt(0) === '.' || spec.charAt(0) === '/') {
      var base = normalize(spec.charAt(0) === '/' ? spec : dir + '/' + spec);
      var r = resolveFile(base) || resolveDirOrFile(base, CJS_CONDS);
      if (!r) throw new Error("Cannot find module '" + spec + "' from " + dir);
      return load(r.file, r.src);
    }
    if (spec.charAt(0) === '#') { var ri = __resolveImports(dir, spec, CJS_CONDS); if (!ri) throw new Error("Package import '" + spec + "' is not defined"); return load(ri.file, ri.src); }
    var r2 = resolveBare(dir, spec, CJS_CONDS);
    if (!r2) throw new Error("Cannot find module '" + spec + "'");
    return load(r2.file, r2.src);
  }
  globalThis.__makeRequire = makeRequire;
  globalThis.__dirnameOf = dirname;
  globalThis.__main = function (entry) {
    var r = resolveFile(entry);
    if (!r) throw new Error('no entry ' + entry);
    return load(r.file, r.src);
  };

  // ---- ESM resolver: called by the engine's module_loader for every import ----
  function identOK(n) { return /^[A-Za-z_$][\w$]*$/.test(n) && n !== 'default'; }
  function resolveESM(spec, referrer) {
    if (spec.indexOf('__bridge:') === 0) {
      var p = spec.slice(9);
      return { name: spec, source: 'import * as __ns from ' + JSON.stringify(p) + ';\nglobalThis.__esmLast = __ns;' };
    }
    var b = builtinOf(spec);
    if (b !== null) {
      var bm = builtinTable[b], names = Object.keys(bm).filter(identOK);
      return { name: 'builtin:' + b, source: 'var __b = globalThis.__builtinModules[' + JSON.stringify(b) + '];\nexport default __b;\n' +
        names.map(function (n) { return 'export var ' + n + ' = __b[' + JSON.stringify(n) + '];'; }).join('\n') };
    }
    var ref = referrer.replace(/^__bridge:/, ''), dir = dirname(ref);
    var r;
    if (spec.charAt(0) === '.' || spec.charAt(0) === '/') {
      var base = normalize(spec.charAt(0) === '/' ? spec : dir + '/' + spec);
      r = resolveFile(base) || resolveDirOrFile(base, ESM_CONDS);
    } else if (spec.charAt(0) === '#') {
      r = __resolveImports(dir, spec, ESM_CONDS);
    } else {
      r = resolveBare(dir, spec, ESM_CONDS);
    }
    if (!r) throw new Error("Cannot find module '" + spec + "' imported from " + ref);
    if (/\.json$/.test(r.file)) return { name: r.file, source: 'export default ' + r.src + ';' };
    if (isESM(r.src)) return { name: r.file, source: r.src };
    // CommonJS imported from ESM: evaluate now (through the same cache) and export its keys.
    var ex = load(r.file, r.src);
    cjsExports[r.file] = ex;
    var keys = (ex !== null && (typeof ex === 'object' || typeof ex === 'function')) ? Object.keys(ex).filter(identOK) : [];
    return { name: r.file, source: 'var __c = globalThis.__cjsExports[' + JSON.stringify(r.file) + '];\nexport default __c;\n' +
      keys.map(function (n) { return 'export var ' + n + ' = __c[' + JSON.stringify(n) + '];'; }).join('\n') };
  }
  globalThis.__resolveESM = function (spec, referrer) {
    try { return resolveESM(spec, referrer); }
    catch (e) { return { error: String((e && e.message) || e) }; }
  };
  globalThis.__cjsKeep = 0;
})();

// ---- I/O: fs, timers, process stdio (over libuv natives __fsSync, __fsAsync, __timerStart, __timerStop, __writeFd) ----
(function () {
  var pendingIo = Object.create(null), nextIo = 1;
  globalThis.__ioDone = function (id, err, result) {
    var cb = pendingIo[id]; delete pendingIo[id];
    if (err) cb(err); else cb(null, result);
  };
  function fsErr(e) {
    var x = new Error(e.message);
    x.errno = e.errno; x.code = e.code; x.syscall = e.syscall; x.path = e.path;
    return x;
  }
  function sync(kind, a, b, asText) {
    var r = __fsSync(kind, a, b, !!asText);
    if (r.err) throw fsErr(r.err);
    return r.result;
  }
  function async(kind, a, b, asText, cb) {
    var id = nextIo++;
    pendingIo[id] = cb;
    __fsAsync(kind, a, b, !!asText, id);
  }
  function textOf(opts) {
    var enc = typeof opts === 'string' ? opts : (opts && opts.encoding);
    return enc === 'utf8' || enc === 'utf-8';
  }
  function fromAB(text, ab) { return text ? ab : new Uint8Array(ab); }
  function mkStat(r) {
    var isF = r[0], isD = r[1];
    return { size: r[2], mtimeMs: r[3], isFile: function () { return isF; }, isDirectory: function () { return isD; } };
  }
  function callbackOf(opts, cb) { return typeof opts === 'function' ? opts : cb; }

  globalThis.__fsAsyncRaw = async;
  globalThis.__fsErrOf = fsErr;
  var fs = {
    readFileSync: function (p, opts) { var t = textOf(opts); return fromAB(t, sync('readFile', String(p), null, t)); },
    writeFileSync: function (p, data) { sync('writeFile', String(p), data, false); },
    existsSync: function (p) { try { sync('stat', String(p), null, false); return true; } catch (e) { return false; } },
    statSync: function (p) { return mkStat(sync('stat', String(p), null, false)); },
    readdirSync: function (p) { return sync('readdir', String(p), null, false); },
    mkdirSync: function (p, opts) {
      p = String(p);
      if (!(opts && opts.recursive)) { sync('mkdir', p, null, false); return undefined; }
      var parts = p.split('/'), cur = p.charAt(0) === '/' ? '' : null;
      for (var i = 0; i < parts.length; i++) {
        if (parts[i] === '') continue;
        cur = cur === null ? parts[i] : cur + '/' + parts[i];
        if (!fs.existsSync(cur)) sync('mkdir', cur, null, false);
      }
      return p;
    },
    unlinkSync: function (p) { sync('unlink', String(p), null, false); },
    rmdirSync: function (p) { sync('rmdir', String(p), null, false); },
    renameSync: function (a, b) { sync('rename', String(a), String(b), false); },

    readFile: function (p, opts, cb) {
      cb = callbackOf(opts, cb); var t = textOf(opts);
      async('readFile', String(p), null, t, function (err, r) { if (err) cb(fsErr(err)); else cb(null, fromAB(t, r)); });
    },
    writeFile: function (p, data, opts, cb) {
      cb = callbackOf(opts, cb);
      async('writeFile', String(p), data, false, function (err) { cb(err ? fsErr(err) : null); });
    },
    stat: function (p, cb) {
      async('stat', String(p), null, false, function (err, r) { if (err) cb(fsErr(err)); else cb(null, mkStat(r)); });
    },
    readdir: function (p, opts, cb) {
      cb = callbackOf(opts, cb);
      async('readdir', String(p), null, false, function (err, r) { if (err) cb(fsErr(err)); else cb(null, r); });
    },
    mkdir: function (p, opts, cb) {
      cb = callbackOf(opts, cb);
      async('mkdir', String(p), null, false, function (err) { cb(err ? fsErr(err) : null); });
    },
    unlink: function (p, cb) { async('unlink', String(p), null, false, function (err) { cb(err ? fsErr(err) : null); }); },
    rmdir: function (p, cb) { async('rmdir', String(p), null, false, function (err) { cb(err ? fsErr(err) : null); }); },
    rename: function (a, b, cb) { async('rename', String(a), String(b), false, function (err) { cb(err ? fsErr(err) : null); }); }
  };
  function promised(fn) {
    return function () {
      var args = Array.prototype.slice.call(arguments);
      return new Promise(function (resolve, reject) {
        args.push(function (err, r) { if (err) reject(err); else resolve(r); });
        fn.apply(null, args);
      });
    };
  }
  fs.promises = {};
  ['readFile', 'writeFile', 'stat', 'readdir', 'mkdir', 'unlink', 'rmdir', 'rename'].forEach(function (k) {
    fs.promises[k] = promised(fs[k]);
  });
  globalThis.__builtinModules.fs = fs;
  globalThis.__builtinModules['fs/promises'] = fs.promises;

  // timers
  var timers = Object.create(null);
  globalThis.__timerFired = function (id) {
    var t = timers[id]; if (!t) return;
    if (!t.repeat) delete timers[id];
    t.fn.apply(null, t.args);
  };
  function schedule(fn, ms, args, repeat, immediate) {
    if (typeof fn !== 'function') throw new TypeError('The "callback" argument must be of type function');
    ms = Number(ms);
    if (!immediate && !(ms >= 1)) ms = 1;
    if (immediate) ms = 0;
    var id = __timerStart(ms, repeat);
    timers[id] = { fn: fn, args: args, repeat: repeat };
    return id;
  }
  function tail(a, from) { return Array.prototype.slice.call(a, from); }
  globalThis.setTimeout = function (fn, ms) { return schedule(fn, ms, tail(arguments, 2), false, false); };
  globalThis.setInterval = function (fn, ms) { return schedule(fn, ms, tail(arguments, 2), true, false); };
  globalThis.setImmediate = function (fn) { return schedule(fn, 0, tail(arguments, 1), false, true); };
  function clear(id) { if (timers[id]) { delete timers[id]; __timerStop(id); } }
  globalThis.clearTimeout = clear; globalThis.clearInterval = clear; globalThis.clearImmediate = clear;

  // process.stdout / stderr / exit
  var proc = globalThis.process;
  proc.stdout = { write: function (s) { __writeFd(1, typeof s === 'string' ? s : String(s)); return true; } };
  proc.stderr = { write: function (s) { __writeFd(2, typeof s === 'string' ? s : String(s)); return true; } };
  proc.exit = function (code) { __exit(code === undefined ? (proc.exitCode || 0) : code); };
})();

// ---- url and util (spike subsets), plus URL, URLSearchParams, TextEncoder and TextDecoder as globals ----
(function () {
  var SPECIAL = { 'http:': '80', 'https:': '443', 'ws:': '80', 'wss:': '443', 'ftp:': '21', 'file:': '' };
  function isSpecial(p) { return Object.prototype.hasOwnProperty.call(SPECIAL, p); }
  function encodeRuns(s, re) { return s.replace(re, function (m) { return encodeURIComponent(m); }); }
  function encPath(s) { return encodeRuns(s, /[\u0000-\u0020"<>`{}#?\u007f-\uffff]+/g); }
  function encQuery(s) { return encodeRuns(s, /[\u0000-\u0020"<>#'\u007f-\uffff]+/g); }
  function encHash(s) { return encodeRuns(s, /[\u0000-\u0020"<>`\u007f-\uffff]+/g); }
  function normPath(p) {
    var trail = /\/\.{1,2}$|\/$/.test(p);
    var out = [];
    p.split('/').forEach(function (seg, i) {
      if (i === 0) return;
      if (seg === '.' ) return;
      if (seg === '..') { out.pop(); return; }
      out.push(seg);
    });
    var r = '/' + out.join('/');
    if (trail && r.charAt(r.length - 1) !== '/') r += '/';
    return r;
  }
  function splitRest(s) {
    var r = { rest: s, search: '', hash: '' };
    var hi = r.rest.indexOf('#'); if (hi >= 0) { r.hash = r.rest.slice(hi); r.rest = r.rest.slice(0, hi); }
    var qi = r.rest.indexOf('?'); if (qi >= 0) { r.search = r.rest.slice(qi); r.rest = r.rest.slice(0, qi); }
    return r;
  }
  function authorityParse(scheme, auth, out) {
    var at = auth.lastIndexOf('@');
    if (at >= 0) {
      var cred = auth.slice(0, at); auth = auth.slice(at + 1);
      var ci = cred.indexOf(':');
      if (ci >= 0) { out.username = cred.slice(0, ci); out.password = cred.slice(ci + 1); } else out.username = cred;
    }
    var pm = /:(\d*)$/.exec(auth);
    if (pm) { out.port = pm[1]; auth = auth.slice(0, pm.index); }
    if (out.port !== '' && out.port !== undefined) {
      var pn = +out.port; if (pn > 65535) return false;
      out.port = String(pn); if (SPECIAL[scheme] === out.port) out.port = '';
    }
    if (auth === '' && isSpecial(scheme) && scheme !== 'file:') return false;
    out.hostname = auth.toLowerCase();
    return true;
  }
  function parseAbs(s) {
    var m = /^([a-zA-Z][a-zA-Z0-9+.\-]*):([\s\S]*)$/.exec(s);
    if (!m) return null;
    var scheme = m[1].toLowerCase() + ':', rest = m[2];
    var out = { protocol: scheme, username: '', password: '', hostname: '', port: '', pathname: '', search: '', hash: '', auth: false };
    var sr = splitRest(rest); rest = sr.rest; out.search = sr.search === '?' ? '' : sr.search; out.hash = sr.hash === '#' ? '' : sr.hash;
    if (isSpecial(scheme)) {
      rest = rest.replace(/\\/g, '/');
      if (scheme === 'file:') {
        if (rest.slice(0, 2) === '//') {
          rest = rest.slice(2); var si = rest.indexOf('/');
          out.hostname = (si < 0 ? rest : rest.slice(0, si)).toLowerCase(); rest = si < 0 ? '' : rest.slice(si);
        } else { if (rest.charAt(0) !== '/') rest = '/' + rest; }
        out.auth = true;
      } else {
        while (rest.slice(0, 2) === '//') rest = rest.slice(1);
        rest = rest.replace(/^\/+/, '/');
        if (rest.charAt(0) === '/') rest = rest.slice(1);
        var si2 = rest.indexOf('/');
        var auth = si2 < 0 ? rest : rest.slice(0, si2); rest = si2 < 0 ? '' : rest.slice(si2);
        if (!authorityParse(scheme, auth, out)) return null;
        out.auth = true;
      }
      out.pathname = normPath(rest === '' ? '/' : rest);
    } else if (rest.slice(0, 2) === '//') {
      rest = rest.slice(2); var si3 = rest.indexOf('/');
      var auth3 = si3 < 0 ? rest : rest.slice(0, si3); rest = si3 < 0 ? '' : rest.slice(si3);
      if (!authorityParse(scheme, auth3, out)) return null;
      out.auth = true; out.pathname = rest;
    } else {
      out.pathname = rest;
    }
    return out;
  }
  function parseInput(input, b) {
    input = input.replace(/^[\u0000-\u0020]+|[\u0000-\u0020]+$/g, '').replace(/[\t\n\r]/g, '');
    var abs = parseAbs(input);
    if (abs) return abs;
    if (!b) return null;
    var fr = '';
    var hi = input.indexOf('#'); if (hi >= 0) { fr = input.slice(hi); input = input.slice(0, hi); }
    if (fr === '#') fr = '';
    var out = { protocol: b.protocol, username: b.username, password: b.password, hostname: b.hostname, port: b.port,
      pathname: b.pathname, search: b.search, hash: fr, auth: b.auth };
    if (input.slice(0, 2) === '//') return parseAbs(b.protocol + input + fr);
    if (input.charAt(0) === '/') {
      var sr = splitRest(input); out.pathname = normPath(sr.rest); out.search = sr.search === '?' ? '' : sr.search;
    } else if (input.charAt(0) === '?') {
      out.search = input === '?' ? '' : input;
    } else if (input !== '') {
      var sr2 = splitRest(input);
      var dir = b.pathname.slice(0, b.pathname.lastIndexOf('/') + 1);
      out.pathname = normPath(dir + sr2.rest); out.search = sr2.search === '?' ? '' : sr2.search;
    }
    return out;
  }
  function finalize(p) {
    p.pathname = encPath(p.pathname);
    p.search = encQuery(p.search);
    p.hash = encHash(p.hash);
    return p;
  }
  function invalidUrl(input) {
    var e = new TypeError('Invalid URL'); e.code = 'ERR_INVALID_URL'; e.input = input; return e;
  }
  var kParts = '__parts', kParams = '__params';

  function URL(input, base) {
    if (!(this instanceof URL)) throw new TypeError("Class constructor URL cannot be invoked without 'new'");
    input = String(input);
    var b = null;
    if (base !== undefined) { b = base instanceof URL ? base[kParts] : parseAbs(String(base)); if (!b) throw invalidUrl(String(base)); }
    var p = parseInput(input, b);
    if (!p) throw invalidUrl(input);
    Object.defineProperty(this, kParts, { value: finalize(p), writable: true });
    Object.defineProperty(this, kParams, { value: null, writable: true });
  }
  function credsOf(p) { return (p.username || p.password) ? p.username + (p.password ? ':' + p.password : '') + '@' : ''; }
  function hostOf(p) { return p.hostname + (p.port ? ':' + p.port : ''); }
  var UP = URL.prototype;
  Object.defineProperty(UP, 'href', { enumerable: true, configurable: true,
    get: function () {
      var p = this[kParts];
      if (isSpecial(p.protocol) || p.auth) return p.protocol + '//' + credsOf(p) + hostOf(p) + p.pathname + p.search + p.hash;
      return p.protocol + p.pathname + p.search + p.hash;
    },
    set: function (v) { var np = parseAbs(String(v)); if (!np) throw invalidUrl(String(v)); this[kParts] = finalize(np); if (this[kParams]) this[kParams].__load(np.search); }
  });
  Object.defineProperty(UP, 'origin', { enumerable: true, configurable: true,
    get: function () { var p = this[kParts]; return isSpecial(p.protocol) && p.protocol !== 'file:' ? p.protocol + '//' + hostOf(p) : 'null'; } });
  function simpleProp(name, get, set) {
    Object.defineProperty(UP, name, { enumerable: true, configurable: true, get: get, set: set });
  }
  simpleProp('protocol', function () { return this[kParts].protocol; },
    function (v) { var s = String(v).replace(/:.*$/, '').toLowerCase(); if (/^[a-z][a-z0-9+.\-]*$/.test(s)) this[kParts].protocol = s + ':'; });
  simpleProp('username', function () { return this[kParts].username; }, function (v) { this[kParts].username = encodeURIComponent(String(v)); });
  simpleProp('password', function () { return this[kParts].password; }, function (v) { this[kParts].password = encodeURIComponent(String(v)); });
  simpleProp('host', function () { return hostOf(this[kParts]); }, function (v) { var m = /^([^:]*)(?::(\d*))?$/.exec(String(v)); if (m) { this[kParts].hostname = m[1].toLowerCase(); if (m[2] !== undefined) this[kParts].port = m[2]; } });
  simpleProp('hostname', function () { return this[kParts].hostname; }, function (v) { this[kParts].hostname = String(v).toLowerCase(); });
  simpleProp('port', function () { return this[kParts].port; }, function (v) { var s = String(v); this[kParts].port = s === '' ? '' : String(parseInt(s, 10)); });
  simpleProp('pathname', function () { return this[kParts].pathname; },
    function (v) { var s = String(v); if (s.charAt(0) !== '/') s = '/' + s; this[kParts].pathname = encPath(normPath(s)); });
  simpleProp('search', function () { return this[kParts].search; },
    function (v) { var s = String(v); if (s.charAt(0) === '?') s = s.slice(1); this[kParts].search = s === '' ? '' : '?' + encQuery(s); if (this[kParams]) this[kParams].__load(this[kParts].search); });
  simpleProp('hash', function () { return this[kParts].hash; },
    function (v) { var s = String(v); if (s.charAt(0) === '#') s = s.slice(1); this[kParts].hash = s === '' ? '' : '#' + encHash(s); });
  simpleProp('searchParams', function () {
    if (!this[kParams]) { this[kParams] = new URLSearchParams(this[kParts].search); this[kParams].__url = this; }
    return this[kParams];
  }, undefined);
  UP.toString = function () { return this.href; };
  UP.toJSON = function () { return this.href; };
  URL.canParse = function (s, b) { try { new URL(s, b); return true; } catch (e) { return false; } };

  function formEnc(s) {
    return encodeURIComponent(s).replace(/[!'()~]/g, function (c) { return '%' + c.charCodeAt(0).toString(16).toUpperCase(); }).replace(/%20/g, '+');
  }
  function formDec(s) {
    s = s.replace(/\+/g, ' ');
    try { return decodeURIComponent(s); } catch (e) { return s; }
  }
  function USP(init) {
    if (!(this instanceof USP)) throw new TypeError("Class constructor URLSearchParams cannot be invoked without 'new'");
    Object.defineProperty(this, '__list', { value: [], writable: true });
    Object.defineProperty(this, '__url', { value: null, writable: true });
    if (init === undefined || init === null) return;
    if (typeof init === 'object' && typeof init[Symbol.iterator] === 'function') {
      for (var it of init) this.__list.push([String(it[0]), String(it[1])]);
    } else if (typeof init === 'object') {
      Object.keys(init).forEach(function (k) { this.__list.push([k, String(init[k])]); }, this);
    } else this.__load(String(init));
  }
  USP.prototype.__load = function (s) {
    this.__list = [];
    if (s.charAt(0) === '?') s = s.slice(1);
    if (s === '') return;
    s.split('&').forEach(function (part) {
      if (part === '') return;
      var i = part.indexOf('=');
      if (i < 0) this.__list.push([formDec(part), '']);
      else this.__list.push([formDec(part.slice(0, i)), formDec(part.slice(i + 1))]);
    }, this);
  };
  USP.prototype.__sync = function () { if (this.__url) { var s = this.toString(); this.__url[kParts].search = s === '' ? '' : '?' + s; } };
  USP.prototype.append = function (k, v) { this.__list.push([String(k), String(v)]); this.__sync(); };
  USP.prototype.delete = function (k) { this.__list = this.__list.filter(function (e) { return e[0] !== String(k); }); this.__sync(); };
  USP.prototype.get = function (k) { var e = this.__list.find(function (x) { return x[0] === String(k); }); return e ? e[1] : null; };
  USP.prototype.getAll = function (k) { return this.__list.filter(function (x) { return x[0] === String(k); }).map(function (x) { return x[1]; }); };
  USP.prototype.has = function (k) { return this.__list.some(function (x) { return x[0] === String(k); }); };
  USP.prototype.set = function (k, v) {
    k = String(k); v = String(v); var found = false, out = [];
    this.__list.forEach(function (e) { if (e[0] === k) { if (!found) { out.push([k, v]); found = true; } } else out.push(e); });
    if (!found) out.push([k, v]);
    this.__list = out; this.__sync();
  };
  USP.prototype.sort = function () { this.__list.sort(function (a, b) { return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0; }); this.__sync(); };
  USP.prototype.forEach = function (fn, thisArg) { this.__list.forEach(function (e) { fn.call(thisArg, e[1], e[0], this); }, this); };
  USP.prototype.keys = function () { return this.__list.map(function (e) { return e[0]; })[Symbol.iterator](); };
  USP.prototype.values = function () { return this.__list.map(function (e) { return e[1]; })[Symbol.iterator](); };
  USP.prototype.entries = function () { return this.__list.map(function (e) { return [e[0], e[1]]; })[Symbol.iterator](); };
  USP.prototype[Symbol.iterator] = USP.prototype.entries;
  USP.prototype.toString = function () { return this.__list.map(function (e) { return formEnc(e[0]) + '=' + formEnc(e[1]); }).join('&'); };
  Object.defineProperty(USP.prototype, 'size', { get: function () { return this.__list.length; }, enumerable: true, configurable: true });

  // ---- TextEncoder / TextDecoder (UTF-8, in JavaScript) ----
  function TextEncoder() {}
  TextEncoder.prototype.encoding = 'utf-8';
  TextEncoder.prototype.encode = function (s) {
    s = s === undefined ? '' : String(s);
    var bytes = [];
    for (var i = 0; i < s.length; i++) {
      var c = s.charCodeAt(i);
      if (c >= 0xd800 && c <= 0xdbff && i + 1 < s.length) {
        var d = s.charCodeAt(i + 1);
        if (d >= 0xdc00 && d <= 0xdfff) { c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00); i++; }
        else c = 0xfffd;
      } else if (c >= 0xd800 && c <= 0xdfff) c = 0xfffd;
      if (c < 0x80) bytes.push(c);
      else if (c < 0x800) bytes.push(0xc0 | (c >> 6), 0x80 | (c & 63));
      else if (c < 0x10000) bytes.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
      else bytes.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 63), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
    }
    return new Uint8Array(bytes);
  };
  function TextDecoder() {}
  TextDecoder.prototype.encoding = 'utf-8';
  TextDecoder.prototype.decode = function (buf) {
    if (buf === undefined) return '';
    var u = buf instanceof ArrayBuffer ? new Uint8Array(buf) : new Uint8Array(buf.buffer, buf.byteOffset || 0, buf.byteLength);
    var out = '';
    for (var i = 0; i < u.length;) {
      var b = u[i], cp = 0xfffd, n = 1;
      if (b < 0x80) cp = b;
      else if (b >= 0xc2 && b < 0xe0 && i + 1 < u.length) { cp = ((b & 31) << 6) | (u[i + 1] & 63); n = 2; }
      else if (b >= 0xe0 && b < 0xf0 && i + 2 < u.length) { cp = ((b & 15) << 12) | ((u[i + 1] & 63) << 6) | (u[i + 2] & 63); n = 3; }
      else if (b >= 0xf0 && b < 0xf5 && i + 3 < u.length) { cp = ((b & 7) << 18) | ((u[i + 1] & 63) << 12) | ((u[i + 2] & 63) << 6) | (u[i + 3] & 63); n = 4; }
      out += String.fromCodePoint(cp);
      i += n;
    }
    return out;
  };

  globalThis.URL = URL; globalThis.URLSearchParams = USP;
  globalThis.TextEncoder = TextEncoder; globalThis.TextDecoder = TextDecoder;

  // ---- url module ----
  function fileURLToPath(u) {
    var url = typeof u === 'string' ? new URL(u) : u;
    if (url.protocol !== 'file:') { var e = new TypeError('The URL must be of scheme file'); e.code = 'ERR_INVALID_URL_SCHEME'; throw e; }
    return decodeURIComponent(url.pathname);
  }
  function pathToFileURL(p) {
    var abs = __builtinModules.path.resolve(String(p));
    var esc = abs.replace(/%/g, '%25').replace(/#/g, '%23').replace(/\?/g, '%3F').replace(/\\/g, '%5C').replace(/\n/g, '%0A').replace(/\r/g, '%0D').replace(/\t/g, '%09');
    return new URL('file://' + esc);
  }
  function legacyParse(s, parseQuery) {
    var o = { protocol: null, slashes: null, auth: null, host: null, port: null, hostname: null, hash: null, search: null, query: null, pathname: null, path: null, href: null };
    var rest = String(s).trim();
    var hi = rest.indexOf('#'); if (hi >= 0) { o.hash = rest.slice(hi); rest = rest.slice(0, hi); }
    var qi = rest.indexOf('?');
    if (qi >= 0) { o.search = rest.slice(qi); o.query = rest.slice(qi + 1); rest = rest.slice(0, qi); }
    else if (parseQuery) { o.search = ''; o.query = {}; }
    var pm = /^([a-zA-Z][a-zA-Z0-9+.\-]*:)/.exec(rest);
    if (pm) { o.protocol = pm[1].toLowerCase(); rest = rest.slice(pm[1].length); }
    if (rest.slice(0, 2) === '//') {
      o.slashes = true; rest = rest.slice(2);
      var si = rest.indexOf('/');
      var auth = si < 0 ? rest : rest.slice(0, si); rest = si < 0 ? '' : rest.slice(si);
      var at = auth.lastIndexOf('@');
      if (at >= 0) { o.auth = decodeURIComponent(auth.slice(0, at)); auth = auth.slice(at + 1); }
      o.host = auth.toLowerCase();
      var pp = /:(\d*)$/.exec(o.host);
      if (pp) { o.port = pp[1] === '' ? null : pp[1]; o.hostname = o.host.slice(0, pp.index); } else o.hostname = o.host;
      if (rest === '' && o.protocol && isSpecial(o.protocol)) rest = '/';
    }
    if (rest !== '') o.pathname = rest;
    else if (o.slashes) o.pathname = null;
    if (o.pathname !== null || o.search !== null) o.path = (o.pathname || '') + (o.search || '');
    o.href = (o.protocol || '') + (o.slashes ? '//' : '') + (o.auth ? o.auth + '@' : '') + (o.host || '') + (o.pathname || '') + (o.search || '') + (o.hash || '');
    if (parseQuery && typeof o.query === 'string') o.query = Object.fromEntries(new USP(o.query));
    return o;
  }
  function Url() {}
  function urlResolve(from, to) {
    try { return new URL(to, new URL(from, 'resolve://')).href.replace(/^resolve:\/\//, ''); }
    catch (e) { try { return new URL(to, from).href; } catch (e2) { return to; } }
  }
  function urlFormat(o) {
    if (o instanceof URL) return o.href;
    if (typeof o === 'string') return o;
    var proto = o.protocol ? (o.protocol.charAt(o.protocol.length - 1) === ':' ? o.protocol : o.protocol + ':') : '';
    var host = o.host || ((o.hostname || '') + (o.port ? ':' + o.port : ''));
    var slashes = o.slashes || isSpecial(proto) || host !== '';
    var auth = o.auth ? encodeURIComponent(o.auth).replace(/%3A/i, ':') + '@' : '';
    var search = o.search || (o.query && typeof o.query === 'object' ? '?' + Object.keys(o.query).map(function (k) { return encodeURIComponent(k) + '=' + encodeURIComponent(String(o.query[k])); }).join('&') : '');
    if (search && search.charAt(0) !== '?') search = '?' + search;
    var hash = o.hash || '';
    if (hash && hash.charAt(0) !== '#') hash = '#' + hash;
    var pathname = o.pathname || '';
    if (host && pathname && pathname.charAt(0) !== '/') pathname = '/' + pathname;
    return proto + (slashes ? '//' : '') + auth + host + pathname + search + hash;
  }
  globalThis.__builtinModules.url = {
    URL: URL, URLSearchParams: USP, fileURLToPath: fileURLToPath, pathToFileURL: pathToFileURL,
    parse: legacyParse, resolve: urlResolve, format: urlFormat, Url: Url
  };

  // ---- util module (subset) ----
  var IDENT = /^[A-Za-z_$][A-Za-z0-9_$]*$/;
  function quoteStr(s) {
    var q = "'";
    if (s.indexOf("'") >= 0) { q = s.indexOf('"') < 0 ? '"' : (s.indexOf('`') < 0 && s.indexOf('${') < 0 ? '`' : "'"); }
    var e = s.replace(/\\/g, '\\\\').replace(/\n/g, '\\n').replace(/\t/g, '\\t').replace(/\r/g, '\\r').replace(/\u0008/g, '\\b').replace(/\f/g, '\\f').replace(/\v/g, '\\v');
    if (q === "'") e = e.replace(/'/g, "\\'");
    return q + e + q;
  }
  function fmtPrim(v) {
    if (typeof v === 'string') return quoteStr(v);
    if (typeof v === 'number') return (v === 0 && 1 / v < 0) ? '-0' : String(v);
    if (typeof v === 'bigint') return String(v) + 'n';
    if (typeof v === 'symbol') return String(v);
    return String(v);
  }
  function ctorName(o) {
    var p = Object.getPrototypeOf(o);
    if (p === null) return null;
    var c = p.constructor;
    return c && c.name ? c.name : '';
  }
  function findCircular(v, stack, found) {
    if (v === null || typeof v !== 'object') return;
    if (stack.indexOf(v) >= 0) { if (found.indexOf(v) < 0) found.push(v); return; }
    stack.push(v);
    var kids = Array.isArray(v) ? v : Object.keys(v).map(function (k) { return v[k]; });
    if (v instanceof Map) kids = Array.from(v.values());
    if (v instanceof Set) kids = Array.from(v.values());
    kids.forEach(function (k) { findCircular(k, stack, found); });
    stack.pop();
  }
  function inspectValue(v, depth, ctx, level) {
    if (v === null || (typeof v !== 'object' && typeof v !== 'function')) return fmtPrim(v);
    if (typeof v === 'function') {
      var isClass = /^class[\s{]/.test(Function.prototype.toString.call(v));
      var base = isClass ? '[class ' + (v.name || '(anonymous)') + ']' : '[Function: ' + (v.name || '(anonymous)') + ']';
      var fk = Object.keys(v);
      if (!fk.length) return base;
      return formatEntries(v, base, '{', '}', fk.map(function (k) { return keyStr(k) + ': ' + inspectValue(v[k], depth + 1, ctx, level + 1); }), ctx, level);
    }
    if (ctx.seen.indexOf(v) >= 0) {
      var idx = ctx.circ.indexOf(v);
      return '[Circular *' + (idx + 1) + ']';
    }
    if (globalThis.__bufInspect && v instanceof Uint8Array && ctorName(v) === 'Buffer') return globalThis.__bufInspect(v);
    if (v instanceof Date) return isNaN(v.getTime()) ? 'Invalid Date' : v.toISOString();
    if (v instanceof RegExp) return String(v);
    if (v instanceof Error) return (v.stack || (v.name + ': ' + v.message));
    if (depth > ctx.depth) return Array.isArray(v) ? '[Array]' : '[' + (ctorName(v) || 'Object') + ']';
    var prefix = '';
    var ci = ctx.circ.indexOf(v);
    ctx.seen.push(v);
    var out, braces;
    if (Array.isArray(v)) {
      braces = ['[', ']'];
      out = v.map(function (x) { return inspectValue(x, depth + 1, ctx, level + 1); });
      var cn = ctorName(v); if (cn !== 'Array' && cn !== null) prefix = cn + '(' + v.length + ') ';
      if (out.length === 0) { ctx.seen.pop(); return prefix + '[]'; }
    } else if (v instanceof Map) {
      braces = ['{', '}'];
      out = Array.from(v.entries()).map(function (e) { return inspectValue(e[0], depth + 1, ctx, level + 1) + ' => ' + inspectValue(e[1], depth + 1, ctx, level + 1); });
      prefix = 'Map(' + v.size + ') ';
      if (out.length === 0) { ctx.seen.pop(); return prefix + '{}'; }
    } else if (v instanceof Set) {
      braces = ['{', '}'];
      out = Array.from(v.values()).map(function (x) { return inspectValue(x, depth + 1, ctx, level + 1); });
      prefix = 'Set(' + v.size + ') ';
      if (out.length === 0) { ctx.seen.pop(); return prefix + '{}'; }
    } else {
      braces = ['{', '}'];
      var keys = Object.keys(v);
      out = keys.map(function (k) { return keyStr(k) + ': ' + inspectValue(v[k], depth + 1, ctx, level + 1); });
      var name = ctorName(v);
      if (name === null) prefix = '[Object: null prototype] ';
      else if (name !== 'Object' && name !== '') prefix = name + ' ';
      if (out.length === 0) { ctx.seen.pop(); return prefix + '{}'; }
    }
    ctx.seen.pop();
    if (ci >= 0) prefix = '<ref *' + (ci + 1) + '> ' + prefix;
    return formatEntries(v, prefix, braces[0], braces[1], out, ctx, level);
  }
  function keyStr(k) { return IDENT.test(k) ? k : quoteStr(k); }
  function formatEntries(v, base, open, close, out, ctx, level) {
    base = base.replace(/\s+$/, '');
    var start = out.length + level * 2 + open.length + base.length + 10;
    var total = out.length + start;
    for (var i = 0; i < out.length; i++) total += out[i].length;
    var joined = out.join(', ');
    if (total <= 80 && joined.indexOf('\n') < 0) {
      return (base ? base + ' ' : '') + open + ' ' + joined + ' ' + close;
    }
    var ind = '\n' + ' '.repeat(level * 2);
    return (base ? base + ' ' : '') + open + ind + '  ' + out.join(',' + ind + '  ') + ind + close;
  }
  function inspect(v, opts) {
    var depth = 2;
    if (opts && typeof opts === 'object' && 'depth' in opts) depth = opts.depth === null ? Infinity : opts.depth;
    var ctx = { seen: [], circ: [], depth: depth };
    if (v !== null && typeof v === 'object') findCircular(v, [], ctx.circ);
    return inspectValue(v, 0, ctx, 0);
  }
  function format() {
    var args = Array.prototype.slice.call(arguments);
    if (args.length === 0) return '';
    var f = args[0];
    var parts = [], ai = 1;
    if (typeof f !== 'string') {
      return args.map(function (a) { return typeof a === 'string' ? a : inspect(a); }).join(' ');
    }
    var s = f.replace(/%[sdifjoOc%]/g, function (m) {
      if (m === '%%') return '%';
      if (ai >= args.length) return m;
      var a = args[ai++];
      switch (m) {
        case '%s': return typeof a === 'string' ? a : typeof a === 'object' && a !== null ? inspect(a, { depth: 0 }) : fmtPrim(a);
        case '%d': return typeof a === 'object' ? 'NaN' : String(Number(a));
        case '%i': return typeof a === 'object' ? 'NaN' : String(parseInt(a, 10));
        case '%f': return String(parseFloat(a));
        case '%j': try { return JSON.stringify(a); } catch (e) { return '[Circular]'; }
        case '%o': case '%O': return inspect(a);
        case '%c': return '';
      }
      return m;
    });
    while (ai < args.length) {
      var a2 = args[ai++];
      s += ' ' + (typeof a2 === 'string' ? a2 : inspect(a2));
    }
    return s;
  }
  function inherits(ctor, superCtor) {
    Object.defineProperty(ctor, 'super_', { value: superCtor, writable: true, configurable: true });
    Object.setPrototypeOf(ctor.prototype, superCtor.prototype);
  }
  function promisify(fn) {
    return function () {
      var self = this, args = Array.prototype.slice.call(arguments);
      return new Promise(function (resolve, reject) {
        args.push(function (err, v) { if (err) reject(err); else resolve(v); });
        fn.apply(self, args);
      });
    };
  }
  var warned = Object.create(null);
  function deprecate(fn, msg, code) {
    return function () {
      if (!warned[code || msg]) {
        warned[code || msg] = true;
        process.stderr.write('(node) ' + (code ? '[' + code + '] ' : '') + 'DeprecationWarning: ' + msg + '\n');
      }
      return fn.apply(this, arguments);
    };
  }
  function deepEq(a, b) {
    if (Object.is(a, b)) return true;
    if (typeof a !== 'object' || typeof b !== 'object' || a === null || b === null) return false;
    if (Object.getPrototypeOf(a) !== Object.getPrototypeOf(b)) return false;
    if (a instanceof Date) return a.getTime() === b.getTime();
    if (a instanceof Map || a instanceof Set) {
      if (a.size !== b.size) return false;
      return deepEq(Array.from(a.entries()), Array.from(b.entries()));
    }
    var ka = Object.keys(a), kb = Object.keys(b);
    if (ka.length !== kb.length) return false;
    return ka.every(function (k) { return Object.prototype.hasOwnProperty.call(b, k) && deepEq(a[k], b[k]); });
  }
  globalThis.__builtinModules.util = {
    inspect: inspect, format: format, formatWithOptions: function (o) { return format.apply(null, Array.prototype.slice.call(arguments, 1)); },
    inherits: inherits, promisify: promisify, deprecate: deprecate,
    debuglog: function () { return function () {}; },
    isDeepStrictEqual: deepEq,
    stripVTControlCharacters: function (s) { return String(s).replace(/\u001b\[[0-9;]*[A-Za-z]/g, ''); },
    TextEncoder: TextEncoder, TextDecoder: TextDecoder,
    types: {
      isPromise: function (v) { return v instanceof Promise; },
      isDate: function (v) { return v instanceof Date; },
      isRegExp: function (v) { return v instanceof RegExp; },
      isMap: function (v) { return v instanceof Map; },
      isSet: function (v) { return v instanceof Set; }
    },
    isArray: Array.isArray
  };
})();

// ---- os, stream, module (spike subsets) ----
(function () {
  var sys = __sysinfo();
  var EE = __builtinModules.events;
  var os = {
    EOL: '\n', devNull: '/dev/null',
    platform: function () { return 'linux'; },
    type: function () { return sys.sysname; },
    arch: function () { return sys.machine === 'x86_64' ? 'x64' : sys.machine; },
    release: function () { return sys.release; },
    hostname: function () { return sys.hostname; },
    homedir: function () { return sys.home; },
    tmpdir: function () { var t = sys.tmp; return t.length > 1 && t.charAt(t.length - 1) === '/' ? t.slice(0, -1) : t; },
    endianness: function () { return 'LE'; },
    cpus: function () { var r = []; for (var i = 0; i < sys.cpus; i++) r.push({ model: 'unknown', speed: 0, times: { user: 0, nice: 0, sys: 0, idle: 0, irq: 0 } }); return r; },
    availableParallelism: function () { return sys.cpus; },
    userInfo: function () { return { uid: sys.uid, gid: sys.gid, username: sys.username, homedir: sys.home, shell: null }; },
    loadavg: function () { return [0, 0, 0]; },
    uptime: function () { return 0; },
    totalmem: function () { return 0; },
    freemem: function () { return 0; },
    networkInterfaces: function () { return {}; },
    constants: { signals: {}, errno: {} }
  };
  __builtinModules.os = os;

  // ---- stream ----
  var nextTick = function (f) { var a = Array.prototype.slice.call(arguments, 1); queueMicrotask(function () { f.apply(null, a); }); };
  function Stream() { EE.call(this); }
  Stream.prototype = Object.create(EE.prototype);
  Stream.prototype.constructor = Stream;
  Stream.prototype.pipe = function (dest) { return pipeTo(this, dest, {}); };
  function pipeTo(src, dest, opts) {
    src.on('data', function (c) { dest.write(c); });
    if (!opts || opts.end !== false) src.on('end', function () { dest.end(); });
    dest.emit('pipe', src);
    return dest;
  }

  function Readable(opts) {
    if (!(this instanceof Readable)) return new Readable(opts);
    Stream.call(this);
    opts = opts || {};
    this._rs = { buf: [], ended: false, endEmitted: false, flowing: null, reading: false, encoding: opts.encoding || null, scheduled: false };
    if (typeof opts.read === 'function') this._read = opts.read;
    if (typeof opts.destroy === 'function') this._destroy = opts.destroy;
  }
  Readable.prototype = Object.create(Stream.prototype);
  Readable.prototype.constructor = Readable;
  Readable.prototype.push = function (chunk) {
    var s = this._rs; s.reading = false;
    if (chunk === null) { s.ended = true; scheduleFlow(this); return false; }
    if (s.encoding && typeof chunk !== 'string') chunk = chunk;
    s.buf.push(chunk); scheduleFlow(this); return true;
  };
  function scheduleFlow(r) {
    var s = r._rs; if (s.scheduled) return; s.scheduled = true;
    nextTick(function () { s.scheduled = false; flow(r); });
  }
  function flow(r) {
    var s = r._rs;
    while (s.flowing && s.buf.length) r.emit('data', s.buf.shift());
    if (s.flowing && !s.ended && s.buf.length === 0 && !s.reading && typeof r._read === 'function') {
      s.reading = true; r._read(16384); return;
    }
    if (s.ended && s.buf.length === 0 && !s.endEmitted) { s.endEmitted = true; r.emit('end'); }
  }
  Readable.prototype.on = function (ev, fn) {
    EE.prototype.on.call(this, ev, fn);
    if (ev === 'data' && this._rs.flowing !== false) this.resume();
    return this;
  };
  Readable.prototype.addListener = Readable.prototype.on;
  Readable.prototype.resume = function () { this._rs.flowing = true; scheduleFlow(this); return this; };
  Readable.prototype.pause = function () { this._rs.flowing = false; return this; };
  Readable.prototype.isPaused = function () { return this._rs.flowing === false; };
  Readable.prototype.setEncoding = function (e) { this._rs.encoding = e; return this; };
  Readable.prototype.read = function () { var s = this._rs; if (s.buf.length) return s.buf.shift(); scheduleFlow(this); return null; };
  Readable.prototype.destroy = function (err) {
    if (typeof this._destroy === 'function') this._destroy(err || null, function () {});
    this.emit('close'); return this;
  };
  Readable.from = function (iterable) {
    var r = new Readable({ read: function () {} });
    var items = Array.from(iterable);
    items.forEach(function (x) { r.push(x); });
    r.push(null);
    return r;
  };

  function Writable(opts) {
    Stream.call(this);
    opts = opts || {};
    this._ws = { queue: [], writing: false, ending: false, finished: false };
    if (typeof opts.write === 'function') this._write = opts.write;
    if (typeof opts.final === 'function') this._final = opts.final;
  }
  Writable.prototype = Object.create(Stream.prototype);
  Writable.prototype.constructor = Writable;
  Writable.prototype.write = function (chunk, enc, cb) {
    if (typeof enc === 'function') { cb = enc; enc = 'utf8'; }
    var s = this._ws;
    if (s.ending) {
      var err = new Error('write after end'); err.code = 'ERR_STREAM_WRITE_AFTER_END';
      nextTick(function () { if (cb) cb(err); this.emit('error', err); }.bind(this));
      return false;
    }
    s.queue.push({ chunk: chunk, enc: enc || 'utf8', cb: cb });
    drainQueue(this);
    return true;
  };
  function drainQueue(w) {
    var s = w._ws;
    if (s.writing || s.queue.length === 0) { if (!s.writing && s.ending) finishWrites(w); return; }
    var item = s.queue.shift();
    s.writing = true;
    var done = false;
    w._write(item.chunk, item.enc, function (err) {
      if (done) return; done = true;
      s.writing = false;
      nextTick(function () {
        if (item.cb) item.cb(err || null);
        if (err) { w.emit('error', err); return; }
        drainQueue(w);
      });
    });
  }
  function finishWrites(w) {
    var s = w._ws;
    if (s.finished || s.writing || s.queue.length) return;
    s.finished = true;
    var fin = function (err) {
      if (err) { w.emit('error', err); return; }
      nextTick(function () { w.emit('finish'); });
    };
    if (typeof w._final === 'function') w._final(fin); else fin(null);
  }
  Writable.prototype.end = function (chunk, enc, cb) {
    if (typeof chunk === 'function') { cb = chunk; chunk = undefined; }
    if (chunk !== undefined && chunk !== null) this.write(chunk, enc);
    var s = this._ws;
    if (!s.ending) { s.ending = true; }
    if (cb) this.once('finish', cb);
    drainQueue(this);
    return this;
  };
  Writable.prototype._write = function (chunk, enc, cb) { cb(new Error('_write() is not implemented')); };

  function Duplex(opts) {
    if (!(this instanceof Duplex)) return new Duplex(opts);
    Readable.call(this, opts);
    Writable.call(this, opts);
  }
  Duplex.prototype = Object.create(Readable.prototype);
  Duplex.prototype.constructor = Duplex;
  ['write', 'end', '_write'].forEach(function (k) { Duplex.prototype[k] = Writable.prototype[k]; });
  Object.defineProperty(Duplex.prototype, '_write', { value: Writable.prototype._write, writable: true, configurable: true });
  function Transform(opts) {
    if (!(this instanceof Transform)) return new Transform(opts);
    Duplex.call(this, opts);
    if (typeof (opts && opts.transform) === 'function') this._transform = opts.transform;
    if (typeof (opts && opts.flush) === 'function') this._flush = opts.flush;
    var self = this;
    this._ws.final = null;
    this._final = function (cb) {
      var finish = function (err, data) {
        if (data !== undefined && data !== null) self.push(data);
        self.push(null);
        cb(err || null);
      };
      if (typeof self._flush === 'function') self._flush(finish); else finish(null);
    };
  }
  Transform.prototype = Object.create(Duplex.prototype);
  Transform.prototype.constructor = Transform;
  Transform.prototype._write = function (chunk, enc, cb) {
    var self = this;
    this._transform(chunk, enc, function (err, data) {
      if (data !== undefined && data !== null) self.push(data);
      cb(err || null);
    });
  };
  Transform.prototype._transform = function (chunk, enc, cb) { cb(null, chunk); };
  function PassThrough(opts) { if (!(this instanceof PassThrough)) return new PassThrough(opts); Transform.call(this, opts); }
  PassThrough.prototype = Object.create(Transform.prototype);
  PassThrough.prototype.constructor = PassThrough;

  function finished(stream, cb) {
    var called = false;
    function done(err) { if (!called) { called = true; cb(err || null); } }
    stream.on('end', function () { done(null); });
    stream.on('finish', function () { done(null); });
    stream.on('error', function (e) { done(e); });
  }
  function pipeline() {
    var args = Array.prototype.slice.call(arguments);
    var cb = typeof args[args.length - 1] === 'function' ? args.pop() : function () {};
    var streams = Array.isArray(args[0]) ? args[0] : args;
    for (var i = 0; i < streams.length - 1; i++) pipeTo(streams[i], streams[i + 1], {});
    var last = streams[streams.length - 1], called = false;
    function done(err) { if (!called) { called = true; cb(err || null); } }
    finished(last, done);
    streams.forEach(function (s) { s.on('error', done); });
    return last;
  }
  var streamPromises = {
    pipeline: function () {
      var args = Array.prototype.slice.call(arguments);
      return new Promise(function (resolve, reject) {
        args.push(function (err) { if (err) reject(err); else resolve(); });
        pipeline.apply(null, args);
      });
    },
    finished: function (s) { return new Promise(function (resolve, reject) { finished(s, function (e) { if (e) reject(e); else resolve(); }); }); }
  };
  Stream.Readable = Readable; Stream.Writable = Writable; Stream.Duplex = Duplex;
  Stream.Transform = Transform; Stream.PassThrough = PassThrough; Stream.Stream = Stream;
  Stream.pipeline = pipeline; Stream.finished = finished; Stream.promises = streamPromises;
  __builtinModules.stream = Stream;
  __builtinModules['stream/promises'] = streamPromises;

  // ---- module ----
  var BUILTINS = ["_http_agent","_http_client","_http_common","_http_incoming","_http_outgoing","_http_server","_stream_duplex","_stream_passthrough","_stream_readable","_stream_transform","_stream_wrap","_stream_writable","_tls_common","_tls_wrap","assert","assert/strict","async_hooks","buffer","child_process","cluster","console","constants","crypto","dgram","diagnostics_channel","dns","dns/promises","domain","events","fs","fs/promises","http","http2","https","inspector","inspector/promises","module","net","os","path","path/posix","path/win32","perf_hooks","process","punycode","querystring","readline","readline/promises","repl","stream","stream/consumers","stream/promises","stream/web","string_decoder","sys","timers","timers/promises","tls","trace_events","tty","url","util","util/types","v8","vm","wasi","worker_threads","zlib"];
  var builtinSet = Object.create(null);
  BUILTINS.forEach(function (n) { builtinSet[n] = true; });
  function isBuiltin(n) { n = String(n); if (n.indexOf('node:') === 0) n = n.slice(5); return !!builtinSet[n]; }
  function fileOf(f) { f = String(f); if (f.indexOf('file://') === 0) f = decodeURIComponent(f.slice(7)); return f; }
  function Module() {}
  Module.builtinModules = BUILTINS;
  Module.isBuiltin = isBuiltin;
  Module.createRequire = function (f) { var file = fileOf(f); return __makeRequire(__dirnameOf(file)); };
  Module.Module = Module;
  __builtinModules.module = Module;
})();

// ---- buffer, string_decoder, tty, fs.realpath (spike subsets) ----
(function () {
  var B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
  var ENCS = { utf8: 1, hex: 1, base64: 1, base64url: 1, latin1: 1, ascii: 1, utf16le: 1 };
  function normEnc(e) {
    if (e === undefined || e === null) return 'utf8';
    var s = String(e).toLowerCase();
    if (s === 'utf-8') s = 'utf8';
    if (s === 'binary') s = 'latin1';
    if (s === 'ucs2' || s === 'ucs-2' || s === 'utf-16le') s = 'utf16le';
    if (!ENCS[s]) { var err = new TypeError('Unknown encoding: ' + e); err.code = 'ERR_UNKNOWN_ENCODING'; throw err; }
    return s;
  }
  function b64enc(u, url) {
    var s = '', i = 0;
    for (; i + 2 < u.length; i += 3) {
      var n = (u[i] << 16) | (u[i + 1] << 8) | u[i + 2];
      s += B64[(n >> 18) & 63] + B64[(n >> 12) & 63] + B64[(n >> 6) & 63] + B64[n & 63];
    }
    var rem = u.length - i;
    if (rem === 1) { var a = u[i] << 16; s += B64[(a >> 18) & 63] + B64[(a >> 12) & 63] + '=='; }
    else if (rem === 2) { var b = (u[i] << 16) | (u[i + 1] << 8); s += B64[(b >> 18) & 63] + B64[(b >> 12) & 63] + B64[(b >> 6) & 63] + '='; }
    if (url) s = s.replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
    return s;
  }
  function b64dec(str) {
    var out = [], acc = 0, bits = 0;
    for (var i = 0; i < str.length; i++) {
      var c = str.charAt(i);
      if (c === '=') break;
      var v = B64.indexOf(c);
      if (c === '-') v = 62; else if (c === '_') v = 63;
      if (v < 0) continue;
      acc = (acc << 6) | v; bits += 6;
      if (bits >= 8) { bits -= 8; out.push((acc >> bits) & 255); }
    }
    return out;
  }
  function hexDec(str) {
    var out = [];
    for (var i = 0; i + 1 < str.length; i += 2) {
      var h = parseInt(str.substr(i, 2), 16);
      if (isNaN(h) || !/^[0-9a-fA-F]{2}$/.test(str.substr(i, 2))) break;
      out.push(h);
    }
    return out;
  }
  function utf8Enc(s) { return Array.from(new TextEncoder().encode(s)); }
  function encBytes(str, enc) {
    switch (normEnc(enc)) {
      case 'utf8': return utf8Enc(str);
      case 'hex': return hexDec(str);
      case 'base64': case 'base64url': return b64dec(str);
      case 'latin1': case 'ascii': var r = []; for (var i = 0; i < str.length; i++) r.push(str.charCodeAt(i) & 255); return r;
      case 'utf16le': var w = []; for (var j = 0; j < str.length; j++) { var c = str.charCodeAt(j); w.push(c & 255, c >> 8); } return w;
    }
  }
  function decBytes(u, enc, start, end) {
    var e = normEnc(enc);
    if (start !== undefined || end !== undefined) u = Array.prototype.slice.call(u, start || 0, end === undefined ? u.length : end);
    switch (e) {
      case 'utf8': return new TextDecoder().decode(Uint8Array.from(u));
      case 'hex': { var h = ''; for (var i = 0; i < u.length; i++) h += (u[i] < 16 ? '0' : '') + u[i].toString(16); return h; }
      case 'base64': return b64enc(u, false);
      case 'base64url': return b64enc(u, true);
      case 'latin1': { var s = ''; for (var k = 0; k < u.length; k++) s += String.fromCharCode(u[k]); return s; }
      case 'ascii': { var t = ''; for (var m = 0; m < u.length; m++) t += String.fromCharCode(u[m] & 127); return t; }
      case 'utf16le': { var x = ''; for (var n = 0; n + 1 < u.length; n += 2) x += String.fromCharCode(u[n] | (u[n + 1] << 8)); return x; }
    }
  }

  class Buffer extends Uint8Array {
    static from(v, a, b) {
      if (typeof v === 'string') return Buffer._of(encBytes(v, a));
      if (v instanceof ArrayBuffer) return new Buffer(v, a || 0, b === undefined ? v.byteLength - (a || 0) : b);
      if (ArrayBuffer.isView(v)) { var r = new Buffer(v.length); for (var i = 0; i < v.length; i++) r[i] = v[i] & 255; return r; }
      if (v && v.type === 'Buffer' && Array.isArray(v.data)) return Buffer.from(v.data);
      if (v !== null && typeof v === 'object' && typeof v.length === 'number') return Buffer._of(Array.from(v, function (x) { return x & 255; }));
      throw new TypeError('The first argument must be of type string or an instance of Buffer, ArrayBuffer, or Array or an Array-like Object.');
    }
    static _of(bytes) { var b = new Buffer(bytes.length); for (var i = 0; i < bytes.length; i++) b[i] = bytes[i]; return b; }
    static alloc(n, fill, enc) { var b = new Buffer(n); if (fill !== undefined && fill !== 0) b.fill(fill, 0, n, enc); return b; }
    static allocUnsafe(n) { return new Buffer(n); }
    static allocUnsafeSlow(n) { return new Buffer(n); }
    static isBuffer(b) { return b instanceof Buffer; }
    static isEncoding(e) { try { normEnc(e); return typeof e === 'string'; } catch (x) { return false; } }
    static byteLength(s, enc) { return typeof s === 'string' ? encBytes(s, enc).length : s.byteLength; }
    static compare(a, b) { return a.compare(b); }
    static concat(list, total) {
      var len = 0; list.forEach(function (b) { len += b.length; });
      if (total !== undefined) len = total;
      var r = Buffer.alloc(len), off = 0;
      list.forEach(function (b) { for (var i = 0; i < b.length && off < len; i++) r[off++] = b[i]; });
      return r;
    }
    toString(enc, s, e) {
      s = s === undefined ? 0 : Math.max(0, s | 0);
      e = e === undefined ? this.length : Math.min(this.length, e | 0);
      if (e <= s) return '';
      return decBytes(this, enc, s, e);
    }
    toJSON() { return { type: 'Buffer', data: Array.from(this) }; }
    equals(o) { return this.compare(o) === 0; }
    compare(o) {
      var n = Math.min(this.length, o.length);
      for (var i = 0; i < n; i++) if (this[i] !== o[i]) return this[i] < o[i] ? -1 : 1;
      return this.length === o.length ? 0 : (this.length < o.length ? -1 : 1);
    }
    slice(s, e) { return this.subarray(s, e); }
    write(str, off, len, enc) {
      if (typeof off === 'string') { enc = off; off = 0; len = undefined; }
      else if (typeof len === 'string') { enc = len; len = undefined; }
      off = off || 0;
      var bytes = encBytes(str, enc);
      var n = Math.min(bytes.length, this.length - off, len === undefined ? Infinity : len);
      for (var i = 0; i < n; i++) this[off + i] = bytes[i];
      return n;
    }
    copy(target, ts, ss, se) {
      ts = ts || 0; ss = ss || 0; se = se === undefined ? this.length : se;
      var n = Math.min(se - ss, target.length - ts), k = 0;
      for (; k < n; k++) target[ts + k] = this[ss + k];
      return k > 0 ? k : 0;
    }
    fill(v, s, e, enc) {
      if (typeof s === 'string') { enc = s; s = 0; e = this.length; }
      s = s || 0; e = e === undefined ? this.length : e;
      if (typeof v === 'string') {
        var bytes = encBytes(v, enc); if (bytes.length === 0) bytes = [0];
        for (var i = s; i < e; i++) this[i] = bytes[(i - s) % bytes.length];
      } else {
        for (var j = s; j < e; j++) this[j] = v & 255;
      }
      return this;
    }
    indexOf(v, from, enc) {
      from = from || 0; if (from < 0) from = Math.max(0, this.length + from);
      var needle = typeof v === 'number' ? [v & 255] : typeof v === 'string' ? encBytes(v, enc) : Array.from(v);
      outer: for (var i = from; i + needle.length <= this.length; i++) {
        for (var k = 0; k < needle.length; k++) if (this[i + k] !== needle[k]) continue outer;
        return i;
      }
      return -1;
    }
    includes(v, from, enc) { return this.indexOf(v, from, enc) !== -1; }
    readUInt8(o) { o = o || 0; return this[o]; }
    readInt8(o) { o = o || 0; var x = this[o]; return x > 127 ? x - 256 : x; }
    readUInt16LE(o) { o = o || 0; return this[o] | (this[o + 1] << 8); }
    readUInt16BE(o) { o = o || 0; return (this[o] << 8) | this[o + 1]; }
    readInt16LE(o) { var x = this.readUInt16LE(o); return x > 32767 ? x - 65536 : x; }
    readInt16BE(o) { var x = this.readUInt16BE(o); return x > 32767 ? x - 65536 : x; }
    readUInt32LE(o) { o = o || 0; return (this[o] | (this[o + 1] << 8) | (this[o + 2] << 16)) + this[o + 3] * 0x1000000; }
    readUInt32BE(o) { o = o || 0; return this[o] * 0x1000000 + ((this[o + 1] << 16) | (this[o + 2] << 8) | this[o + 3]); }
    readInt32LE(o) { o = o || 0; return this[o] | (this[o + 1] << 8) | (this[o + 2] << 16) | (this[o + 3] << 24); }
    readInt32BE(o) { o = o || 0; return (this[o] << 24) | (this[o + 1] << 16) | (this[o + 2] << 8) | this[o + 3]; }
    readDoubleLE(o) { return new DataView(this.buffer, this.byteOffset).getFloat64(o || 0, true); }
    readDoubleBE(o) { return new DataView(this.buffer, this.byteOffset).getFloat64(o || 0, false); }
    readFloatLE(o) { return new DataView(this.buffer, this.byteOffset).getFloat32(o || 0, true); }
    readFloatBE(o) { return new DataView(this.buffer, this.byteOffset).getFloat32(o || 0, false); }
    writeUInt8(v, o) { o = o || 0; this[o] = v; return o + 1; }
    writeInt8(v, o) { o = o || 0; this[o] = v & 255; return o + 1; }
    writeUInt16LE(v, o) { o = o || 0; this[o] = v; this[o + 1] = v >> 8; return o + 2; }
    writeUInt16BE(v, o) { o = o || 0; this[o] = v >> 8; this[o + 1] = v; return o + 2; }
    writeInt16LE(v, o) { return this.writeUInt16LE(v & 0xffff, o); }
    writeInt16BE(v, o) { return this.writeUInt16BE(v & 0xffff, o); }
    writeUInt32LE(v, o) { o = o || 0; this[o] = v; this[o + 1] = v >> 8; this[o + 2] = v >> 16; this[o + 3] = v >>> 24; return o + 4; }
    writeUInt32BE(v, o) { o = o || 0; this[o] = v >>> 24; this[o + 1] = v >> 16; this[o + 2] = v >> 8; this[o + 3] = v; return o + 4; }
    writeInt32LE(v, o) { return this.writeUInt32LE(v >>> 0, o); }
    writeInt32BE(v, o) { return this.writeUInt32BE(v >>> 0, o); }
    writeDoubleLE(v, o) { new DataView(this.buffer, this.byteOffset).setFloat64(o || 0, v, true); return (o || 0) + 8; }
    writeDoubleBE(v, o) { new DataView(this.buffer, this.byteOffset).setFloat64(o || 0, v, false); return (o || 0) + 8; }
  }
  Buffer.poolSize = 8192;
  globalThis.Buffer = Buffer;
  globalThis.__bufInspect = function (b) {
    var n = Math.min(b.length, 50), s = '<Buffer';
    for (var i = 0; i < n; i++) s += ' ' + (b[i] < 16 ? '0' : '') + b[i].toString(16);
    if (b.length > 50) s += ' ... ' + (b.length - 50) + ' more byte' + (b.length - 50 > 1 ? 's' : '');
    return s + '>';
  };
  __builtinModules.buffer = { Buffer: Buffer, kMaxLength: 4294967296, constants: { MAX_LENGTH: 4294967296, MAX_STRING_LENGTH: 536870888 } };

  // string_decoder
  function StringDecoder(enc) {
    if (!(this instanceof StringDecoder)) return new StringDecoder(enc);
    this.encoding = normEnc(enc); this._pending = [];
  }
  StringDecoder.prototype.write = function (buf) {
    var bytes = this._pending.concat(Array.from(buf)), keep = 0, n = bytes.length, enc = this.encoding;
    if (enc === 'utf8') {
      for (var k = 1; k <= Math.min(3, n); k++) {
        var b = bytes[n - k];
        if ((b & 0xc0) === 0x80) continue;
        var need = b >= 0xf0 && b < 0xf8 ? 4 : b >= 0xe0 ? 3 : b >= 0xc0 ? 2 : 1;
        if (need > k) keep = k;
        break;
      }
    } else if (enc === 'utf16le') keep = n % 2;
    else if (enc === 'base64' || enc === 'base64url') keep = n % 3;
    this._pending = bytes.slice(n - keep);
    return decBytes(bytes.slice(0, n - keep), enc);
  };
  StringDecoder.prototype.end = function (buf) {
    var s = buf ? this.write(buf) : '';
    if (this._pending.length) { s += this.encoding === 'utf8' ? '\ufffd' : decBytes(this._pending, this.encoding); this._pending = []; }
    return s;
  };
  __builtinModules.string_decoder = { StringDecoder: StringDecoder };

  // tty
  var Writable = __builtinModules.stream.Writable;
  function WriteStream(fd) {
    if (!(this instanceof WriteStream)) return new WriteStream(fd);
    Writable.call(this, { write: function (chunk, enc, cb) { __writeFd(this.fd, String(chunk)); cb(); } });
    this.fd = fd; this.isTTY = true;
    this.columns = 80; this.rows = 24;
  }
  WriteStream.prototype = Object.create(Writable.prototype);
  WriteStream.prototype.constructor = WriteStream;
  __builtinModules.tty = {
    isatty: function (fd) { return __isatty(fd | 0); },
    ReadStream: function () { throw new Error('tty.ReadStream is not supported in this spike'); },
    WriteStream: WriteStream
  };

  // fs.realpath (sync, .native, callback)
  var fsm = __builtinModules.fs;
  fsm.realpathSync = function (p) { return __fsSync('realpath', String(p), null, true).result; };
  fsm.realpathSync.native = fsm.realpathSync;
  fsm.realpath = function (p, opts, cb) {
    cb = typeof opts === 'function' ? opts : cb;
    __fsAsyncRaw('realpath', String(p), null, true, function (err, r) { if (err) cb(__fsErrOf(err)); else cb(null, r); });
  };
  fsm.realpath.native = fsm.realpath;
  fsm.promises.realpath = function (p) {
    return new Promise(function (res, rej) { fsm.realpath(p, function (e, r) { if (e) rej(e); else res(r); }); });
  };
})();

// console: Node's console goes through util.format (the engine's own object layout is different)
(function () {
  var fmt = __builtinModules.util.format;
  function emit(fd) { return function () { __writeFd(fd, fmt.apply(null, arguments) + '\n'); }; }
  console.log = emit(1); console.info = emit(1);
  console.warn = emit(2); console.error = emit(2);
  console.debug = emit(1);
})();

// process: an event emitter with umask
(function () {
  var EE = __builtinModules.events, proc = globalThis.process;
  ['on', 'once', 'off', 'emit', 'addListener', 'removeListener', 'prependListener', 'listeners', 'listenerCount', 'removeAllListeners', 'setMaxListeners', 'eventNames'].forEach(function (k) {
    proc[k] = EE.prototype[k];
  });
  EE.init.call(proc);
  proc.umask = function () { return 18; };
})();

// ---- crypto (spike subset: OpenSSL digests and HMAC, getrandom) ----
(function () {
  var NAMES = ['md5', 'sha1', 'sha224', 'sha256', 'sha384', 'sha512', 'sha3-224', 'sha3-256', 'sha3-384', 'sha3-512', 'ripemd160', 'blake2b512', 'blake2s256'];
  function bytesOf(data, enc) {
    if (typeof data === 'string') return Buffer.from(data, enc);
    if (data instanceof ArrayBuffer) return new Uint8Array(data);
    if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
    var err = new TypeError('The "data" argument must be of type string or an instance of Buffer, TypedArray, or DataView.');
    err.code = 'ERR_INVALID_ARG_TYPE'; throw err;
  }
  function concatBytes(chunks) {
    var len = 0; chunks.forEach(function (c) { len += c.length; });
    var out = new Uint8Array(len), off = 0;
    chunks.forEach(function (c) { out.set(c, off); off += c.length; });
    return out;
  }
  function output(u8, enc) {
    var b = Buffer.from(u8.buffer, u8.byteOffset, u8.byteLength);
    return enc === undefined || enc === 'buffer' ? Buffer.from(b) : b.toString(enc);
  }
  function Hash(alg, key) {
    if (!(this instanceof Hash)) return new Hash(alg, key);
    this._alg = String(alg).toLowerCase(); this._key = key; this._chunks = []; this._done = false;
    if (__digest(this._alg, new Uint8Array(0)) === undefined) {
      var e = new Error('Digest method not supported'); throw e;
    }
  }
  Hash.prototype.update = function (data, enc) {
    if (this._done) { var e = new Error('Digest already called'); e.code = 'ERR_CRYPTO_HASH_FINALIZED'; throw e; }
    this._chunks.push(new Uint8Array(bytesOf(data, enc)));
    return this;
  };
  Hash.prototype.digest = function (enc) {
    if (this._done) { var e = new Error('Digest already called'); e.code = 'ERR_CRYPTO_HASH_FINALIZED'; throw e; }
    this._done = true;
    var all = concatBytes(this._chunks);
    var ab = this._key === undefined ? __digest(this._alg, all) : __hmac(this._alg, bytesOf(this._key), all);
    return output(new Uint8Array(ab), enc);
  };
  Hash.prototype.copy = function () {
    var h = new Hash(this._alg, this._key); h._chunks = this._chunks.slice(); return h;
  };
  function Hmac(alg, key) {
    if (!(this instanceof Hmac)) return new Hmac(alg, key);
    if (__hmac(String(alg).toLowerCase(), new Uint8Array(0), new Uint8Array(0)) === undefined) {
      throw new Error('Invalid digest: ' + alg);
    }
    Hash.call(this, alg, key === undefined ? new Uint8Array(0) : key);
  }
  Hmac.prototype = Object.create(Hash.prototype);
  Hmac.prototype.constructor = Hmac;

  function randomBytes(n, cb) {
    var bytes = Buffer.from(new Uint8Array(__random(n)));
    if (typeof cb === 'function') { queueMicrotask(function () { cb(null, bytes); }); return undefined; }
    return bytes;
  }
  function randomFillSync(buf) {
    var r = new Uint8Array(__random(buf.byteLength));
    new Uint8Array(buf.buffer || buf, buf.byteOffset || 0, buf.byteLength).set(r);
    return buf;
  }
  function randomUUID() {
    var b = new Uint8Array(__random(16));
    b[6] = (b[6] & 0x0f) | 0x40; b[8] = (b[8] & 0x3f) | 0x80;
    var h = ''; for (var i = 0; i < 16; i++) h += (b[i] < 16 ? '0' : '') + b[i].toString(16);
    return h.slice(0, 8) + '-' + h.slice(8, 12) + '-' + h.slice(12, 16) + '-' + h.slice(16, 20) + '-' + h.slice(20);
  }
  function randomInt(min, max, cb) {
    if (max === undefined || typeof max === 'function') { cb = max; max = min; min = 0; }
    var range = max - min, v;
    do {
      var b = new Uint8Array(__random(6));
      var x = 0; for (var i = 0; i < 6; i++) x = x * 256 + b[i];
      v = x % range;
    } while (x - v > Math.pow(2, 48) - range);
    var r = min + v;
    if (typeof cb === 'function') { queueMicrotask(function () { cb(null, r); }); return undefined; }
    return r;
  }
  function timingSafeEqual(a, b) {
    if (a.byteLength !== b.byteLength) { var e = new RangeError('Input buffers must have the same byte length'); e.code = 'ERR_CRYPTO_TIMING_SAFE_EQUAL_LENGTH'; throw e; }
    var x = new Uint8Array(a.buffer || a, a.byteOffset || 0, a.byteLength), y = new Uint8Array(b.buffer || b, b.byteOffset || 0, b.byteLength);
    var d = 0; for (var i = 0; i < x.length; i++) d |= x[i] ^ y[i];
    return d === 0;
  }
  var crypto = {
    createHash: function (alg) { return new Hash(alg); },
    createHmac: function (alg, key) { return new Hmac(alg, key); },
    hash: function (alg, data, enc) { return new Hash(alg).update(data).digest(enc || 'hex'); },
    randomBytes: randomBytes, randomFillSync: randomFillSync, randomUUID: randomUUID, randomInt: randomInt,
    timingSafeEqual: timingSafeEqual,
    getHashes: function () { return NAMES.slice(); },
    getRandomValues: function (arr) { randomFillSync(arr); return arr; },
    webcrypto: null
  };
  crypto.webcrypto = { getRandomValues: crypto.getRandomValues, randomUUID: randomUUID };
  __builtinModules.crypto = crypto;
  globalThis.crypto = { getRandomValues: crypto.getRandomValues, randomUUID: randomUUID, subtle: undefined };
})();

// ---- assert, timers/promises, constants, and the package.json "imports" field (#specifiers) ----
(function () {
  var util = __builtinModules.util;
  function AssertionError(opts) {
    var e = new Error(opts.message);
    Object.setPrototypeOf(e, AssertionError.prototype);
    e.name = 'AssertionError'; e.code = 'ERR_ASSERTION';
    e.actual = opts.actual; e.expected = opts.expected; e.operator = opts.operator; e.generatedMessage = !opts.userMessage;
    return e;
  }
  AssertionError.prototype = Object.create(Error.prototype);
  AssertionError.prototype.constructor = AssertionError;
  function fail(actual, expected, message, operator, dflt) {
    if (message instanceof Error) throw message;
    throw AssertionError({ message: message !== undefined ? message : dflt, actual: actual, expected: expected, operator: operator, userMessage: message !== undefined });
  }
  function ok(v, msg) { if (!v) fail(v, true, msg, '==', 'The expression evaluated to a falsy value:\n\n  assert.ok(' + util.inspect(v) + ')\n'); }
  var assert = function (v, msg) { if (!v) fail(v, true, msg, '==', 'The expression evaluated to a falsy value'); };
  assert.ok = ok;
  assert.AssertionError = AssertionError;
  assert.fail = function (msg) { fail(undefined, undefined, msg === undefined ? 'Failed' : msg, 'fail', 'Failed'); };
  assert.equal = function (a, b, msg) { if (!(a == b || (a !== a && b !== b))) fail(a, b, msg, '==', util.inspect(a) + ' == ' + util.inspect(b)); };
  assert.notEqual = function (a, b, msg) { if (a == b) fail(a, b, msg, '!=', util.inspect(a) + ' != ' + util.inspect(b)); };
  assert.strictEqual = function (a, b, msg) { if (!Object.is(a, b)) fail(a, b, msg, 'strictEqual', 'Expected values to be strictly equal:\n\n' + util.inspect(a) + ' !== ' + util.inspect(b) + '\n'); };
  assert.notStrictEqual = function (a, b, msg) { if (Object.is(a, b)) fail(a, b, msg, 'notStrictEqual', 'Expected "actual" to be strictly unequal to: ' + util.inspect(b)); };
  assert.deepEqual = function (a, b, msg) { if (!util.isDeepStrictEqual(a, b)) fail(a, b, msg, 'deepEqual', 'Expected values to be loosely deep-equal'); };
  assert.deepStrictEqual = function (a, b, msg) { if (!util.isDeepStrictEqual(a, b)) fail(a, b, msg, 'deepStrictEqual', 'Expected values to be strictly deep-equal:'); };
  assert.notDeepStrictEqual = function (a, b, msg) { if (util.isDeepStrictEqual(a, b)) fail(a, b, msg, 'notDeepStrictEqual', 'Expected "actual" not to be strictly deep-equal to "expected"'); };
  assert.notDeepEqual = function (a, b, msg) { if (util.isDeepStrictEqual(a, b)) fail(a, b, msg, 'notDeepEqual', 'Expected "actual" not to be loosely deep-equal to "expected"'); };
  assert.match = function (s, re, msg) { if (!re.test(s)) fail(s, re, msg, 'match', 'The input did not match the regular expression ' + String(re) + '. Input:\n\n' + util.inspect(s) + '\n'); };
  function matches(err, expected) {
    if (expected === undefined) return true;
    if (typeof expected === 'function') {
      if (expected.prototype !== undefined && err instanceof expected) return true;
      if (Error.isPrototypeOf(expected) || expected === Error) return false;
      return expected(err) === true;
    }
    if (expected instanceof RegExp) return expected.test(String(err && err.message !== undefined ? err.message : err));
    if (typeof expected === 'object') return Object.keys(expected).every(function (k) {
      var ev = expected[k], av = err[k];
      return ev instanceof RegExp ? ev.test(av) : util.isDeepStrictEqual(av, ev);
    });
    return true;
  }
  assert.throws = function (fn, expected, msg) {
    if (typeof expected === 'string') { msg = expected; expected = undefined; }
    var threw = false, err;
    try { fn(); } catch (e) { threw = true; err = e; }
    if (!threw) fail(undefined, expected, msg, 'throws', 'Missing expected exception' + (msg ? '' : '.'));
    if (!matches(err, expected)) throw err;
  };
  assert.doesNotThrow = function (fn, msg) {
    try { fn(); } catch (e) { fail(e, undefined, typeof msg === 'string' ? msg : undefined, 'doesNotThrow', 'Got unwanted exception.\nActual message: "' + (e && e.message) + '"'); }
  };
  assert.rejects = function (p, expected, msg) {
    var pr = typeof p === 'function' ? p() : p;
    return pr.then(function () { fail(undefined, expected, msg, 'rejects', 'Missing expected rejection.'); },
      function (err) { if (!matches(err, expected)) throw err; });
  };
  assert.doesNotReject = function (p) { return (typeof p === 'function' ? p() : p).then(function () {}, function (e) { fail(e, undefined, undefined, 'doesNotReject', 'Got unwanted rejection.'); }); };
  assert.strict = assert;
  __builtinModules.assert = assert;
  __builtinModules['assert/strict'] = assert;

  // timers/promises
  __builtinModules['timers/promises'] = {
    setTimeout: function (ms, value) { return new Promise(function (res) { setTimeout(function () { res(value); }, ms); }); },
    setImmediate: function (value) { return new Promise(function (res) { setImmediate(function () { res(value); }); }); }
  };

  // constants (fs flags, access modes)
  __builtinModules.constants = {
    O_RDONLY: 0, O_WRONLY: 1, O_RDWR: 2, O_CREAT: 64, O_EXCL: 128, O_TRUNC: 512, O_APPEND: 1024,
    F_OK: 0, R_OK: 4, W_OK: 2, X_OK: 1, COPYFILE_EXCL: 1,
    S_IFMT: 61440, S_IFREG: 32768, S_IFDIR: 16384, S_IFLNK: 40960
  };

  // "imports" field: "#name" specifiers resolved through the nearest package.json
  var origResolve = null;
  globalThis.__resolveImports = function (dir, spec, conds) {
    for (var d = dir; ; d = __dirnameOf(d)) {
      var pj = __readFile(d + '/package.json');
      if (pj !== undefined) {
        var meta = JSON.parse(pj);
        if (meta.imports !== undefined) {
          var t = meta.imports[spec];
          if (t === undefined) break;
          var target = null;
          if (typeof t === 'string') target = t;
          else if (Array.isArray(t)) { for (var j = 0; j < t.length && !target; j++) target = typeof t[j] === 'string' ? t[j] : null; }
          else { var keys = Object.keys(t); for (var k = 0; k < keys.length && !target; k++) if (conds.indexOf(keys[k]) >= 0) target = typeof t[keys[k]] === 'string' ? t[keys[k]] : null; }
          if (!target) break;
          return { file: d + '/' + target.replace(/^\.\//, ''), src: __readFile(d + '/' + target.replace(/^\.\//, '')) };
        }
        break;
      }
      if (d === '/') break;
    }
    return null;
  };
})();

// ---- zlib (system libz through dlopen) and the http_parser request reader ----
(function () {
  function input(data, enc) {
    if (typeof data === 'string') return Buffer.from(data, enc);
    if (data instanceof ArrayBuffer) return Buffer.from(new Uint8Array(data));
    if (ArrayBuffer.isView(data)) return Buffer.from(new Uint8Array(data.buffer, data.byteOffset, data.byteLength));
    var err = new TypeError('The "buffer" argument must be of type string or an instance of Buffer, TypedArray, DataView, or ArrayBuffer.');
    err.code = 'ERR_INVALID_ARG_TYPE'; throw err;
  }
  function run(mode, data, opts) {
    var level = opts && opts.level !== undefined ? opts.level : -1;
    return Buffer.from(new Uint8Array(__zlib(mode, input(data), level)));
  }
  var zlib = {
    constants: { Z_NO_COMPRESSION: 0, Z_BEST_SPEED: 1, Z_BEST_COMPRESSION: 9, Z_DEFAULT_COMPRESSION: -1 },
    deflateSync: function (d, o) { return run('deflate', d, o); },
    gzipSync: function (d, o) { return run('gzip', d, o); },
    deflateRawSync: function (d, o) { return run('raw', d, o); },
    inflateSync: function (d) { return run('inflate', d); },
    gunzipSync: function (d) { return run('gunzip', d); },
    inflateRawSync: function (d) { return run('inflateRaw', d); }
  };
  ['deflate', 'gzip', 'deflateRaw', 'inflate', 'gunzip', 'inflateRaw'].forEach(function (name) {
    zlib[name] = function (d, o, cb) {
      if (typeof o === 'function') { cb = o; o = undefined; }
      var res, err = null;
      try { res = zlib[name + 'Sync'](d, o); } catch (e) { err = e; }
      queueMicrotask(function () { cb(err, res); });
    };
  });
  __builtinModules.zlib = zlib;

  __builtinModules._http_common = {
    parseRequest: function (data) { return JSON.parse(__httpParseRequest(input(data))); }
  };
})();

// fs.constants (Linux values, as Node reports them)
(function () {
  __builtinModules.fs.constants = Object.assign({}, __builtinModules.constants, {
    O_NOFOLLOW: 131072, O_DIRECTORY: 65536, O_SYNC: 1052672, O_NONBLOCK: 2048
  });
})();

// ---- child_process over the libuv natives (__spawn, __spawnSync, __childEvent) ----
(function () {
  var EE = __builtinModules.events;
  var stream = __builtinModules.stream;
  var SIGNALS = { 1: 'SIGHUP', 2: 'SIGINT', 3: 'SIGQUIT', 6: 'SIGABRT', 9: 'SIGKILL', 10: 'SIGUSR1', 11: 'SIGSEGV',
    12: 'SIGUSR2', 13: 'SIGPIPE', 14: 'SIGALRM', 15: 'SIGTERM' };
  var SIGNUM = {};
  Object.keys(SIGNALS).forEach(function (k) { SIGNUM[SIGNALS[k]] = +k; });

  function toBuf(u8) { return Buffer.from(new Uint8Array(u8)); }
  function stdioSpec(stdio) {
    if (stdio === undefined || stdio === 'pipe') return 'ppp';
    if (stdio === 'inherit') return 'iii';
    if (stdio === 'ignore') return 'nnn';
    var out = '';
    for (var i = 0; i < 3; i++) {
      var s = Array.isArray(stdio) ? stdio[i] : stdio;
      out += s === 'inherit' || s === i ? 'i' : s === 'ignore' || s === undefined && i > 2 ? 'n' : 'p';
    }
    return out;
  }
  // cmd/args/opts as Node reads them; shell: true runs the command line through /bin/sh -c
  function plan(cmd, args, opts) {
    if (!Array.isArray(args)) { opts = args; args = []; }
    opts = opts || {};
    var file = String(cmd), argv = args.map(String);
    if (opts.shell) {
      file = typeof opts.shell === 'string' ? opts.shell : '/bin/sh';
      argv = ['-c', [String(cmd)].concat(argv).join(' ')];
    }
    var env = opts.env || process.env;
    return { file: file, args: argv, cwd: opts.cwd || '',
      envNul: Object.keys(env).map(function (k) { return k + '=' + env[k]; }).join('\0'),
      spec: stdioSpec(opts.stdio), encoding: opts.encoding, input: opts.input };
  }
  function argNul(p) { return [p.file].concat(p.args).join('\0'); }
  function cmdLine(file, args) { return [file].concat(args).join(' '); }

  var live = Object.create(null);
  function signalOf(n) { return n ? (SIGNALS[n] || 'SIG' + n) : null; }
  function maybeClose(id) {
    var rec = live[id];
    if (!rec || !rec.exited || rec.pending > 0) return;
    delete live[id];
    rec.child.emit('close', rec.code, rec.signal);
  }

  function ChildProcess() { EE.call(this); this.pid = undefined; this.exitCode = null; this.signalCode = null; this.killed = false; }
  ChildProcess.prototype = Object.create(EE.prototype);
  ChildProcess.prototype.constructor = ChildProcess;
  ChildProcess.prototype.kill = function (sig) {
    if (this._id === undefined || this.exitCode !== null || this.signalCode !== null) return false;
    var n = typeof sig === 'number' ? sig : (SIGNUM[sig || 'SIGTERM'] || 15);
    var ok = __childKill(this._id, n);
    if (ok) this.killed = true;
    return ok;
  };

  function spawn(cmd, args, opts) {
    var p = plan(cmd, args, opts);
    var child = new ChildProcess();
    var id = __spawn(p.file, argNul(p), p.cwd, p.envNul, p.spec);
    if (typeof id === 'string') {
      var err = new Error('spawn ' + p.file + ' ' + id);
      err.errno = id; err.code = id; err.syscall = 'spawn ' + p.file; err.path = p.file; err.spawnargs = p.args;
      process.nextTick(function () { child.emit('error', err); child.emit('close', -2, null); });
      return child;
    }
    child._id = id;
    child.pid = __childPid(id);
    var piped = 0;
    var rec = live[id] = { child: child, pending: 0, exited: false, code: null, signal: null };
    if (p.spec[0] === 'p') {
      child.stdin = new stream.Writable({
        write: function (chunk, enc, cb) { __childWrite(id, typeof chunk === 'string' ? Buffer.from(chunk, enc) : chunk); cb(); },
        final: function (cb) { __childEnd(id); cb(); }
      });
    } else child.stdin = null;
    [1, 2].forEach(function (fd) {
      var name = fd === 1 ? 'stdout' : 'stderr';
      if (p.spec[fd] === 'p') {
        piped++; rec.pending++;
        child[name] = new stream.Readable({ read: function () {} });
      } else child[name] = null;
    });
    rec.streams = child;
    child._ended = 0;
    child._expectEnds = piped;
    if (p.input !== undefined && child.stdin) { child.stdin.end(p.input); }
    return child;
  }
  globalThis.__childEvent = function (id, type, a, b) {
    var rec = live[id];
    if (!rec) return;
    var child = rec.child;
    if (type === 'data') {
      var s = a === 1 ? child.stdout : child.stderr;
      if (s) s.push(toBuf(b));
    } else if (type === 'end') {
      var st = a === 1 ? child.stdout : child.stderr;
      if (st) st.push(null);
      rec.pending--;
      maybeClose(id);
    } else if (type === 'exit') {
      rec.exited = true;
      rec.code = a === 0 && b ? null : a;
      rec.signal = signalOf(b);
      child.exitCode = rec.code;
      child.signalCode = rec.signal;
      child.emit('exit', rec.code, rec.signal);
      maybeClose(id);
    }
  };

  function finish(child, encoding, cb, cmdText, cmdFile, cmdArgs) {
    var out = [], err = [];
    var enc = encoding && encoding !== 'buffer' ? encoding : null;
    child.stdout && child.stdout.on('data', function (c) { out.push(c); });
    child.stderr && child.stderr.on('data', function (c) { err.push(c); });
    child.on('close', function (code, signal) {
      var so = Buffer.concat(out), se = Buffer.concat(err);
      var stdout = enc ? so.toString(enc) : so, stderr = enc ? se.toString(enc) : se;
      var e = null;
      if (code !== 0) {
        e = new Error('Command failed: ' + cmdText + '\n' + se.toString());
        e.code = code; e.killed = child.killed; e.signal = signal; e.cmd = cmdText;
      }
      cb && cb(e, stdout, stderr);
    });
    child.on('error', function (er) { cb && cb(er, enc ? '' : Buffer.alloc(0), enc ? '' : Buffer.alloc(0)); cb = null; });
  }
  function exec(command, opts, cb) {
    if (typeof opts === 'function') { cb = opts; opts = {}; }
    opts = Object.assign({}, opts || {}, { shell: opts && opts.shell || true });
    var child = spawn(command, [], opts);
    finish(child, opts.encoding || 'utf8', cb, command, '/bin/sh', []);
    return child;
  }
  function execFile(file, args, opts, cb) {
    if (typeof args === 'function') { cb = args; args = []; opts = {}; }
    else if (typeof opts === 'function') { cb = opts; opts = Array.isArray(args) ? {} : args; if (!Array.isArray(args)) args = []; }
    if (!Array.isArray(args)) { opts = args; args = []; }
    opts = opts || {};
    var child = spawn(file, args, opts);
    finish(child, opts.encoding || 'utf8', cb, cmdLine(file, args), file, args);
    return child;
  }

  function spawnSync(cmd, args, opts) {
    var p = plan(cmd, args, opts);
    var input = p.input === undefined ? new Uint8Array(0) : (typeof p.input === 'string' ? Buffer.from(p.input) : p.input);
    var r = __spawnSync(p.file, argNul(p), p.cwd, p.envNul, p.spec, input);
    var enc = p.encoding && p.encoding !== 'buffer' ? p.encoding : null;
    var so = toBuf(r.stdout), se = toBuf(r.stderr);
    var stdout = p.spec[1] === 'p' ? (enc ? so.toString(enc) : so) : null;
    var stderr = p.spec[2] === 'p' ? (enc ? se.toString(enc) : se) : null;
    var res = { pid: 0, output: [null, stdout, stderr], stdout: stdout, stderr: stderr,
      status: r.exited ? r.status : null, signal: r.exited && r.signal ? signalOf(r.signal) : null };
    if (r.error) {
      var err = new Error('spawnSync ' + p.file + ' ' + r.error);
      err.errno = r.error; err.code = r.error; err.syscall = 'spawnSync ' + p.file; err.path = p.file; err.spawnargs = p.args;
      res.error = err; res.status = null;
    }
    return res;
  }
  function execSync(command, opts) {
    opts = Object.assign({}, opts || {});
    var r = spawnSync(command, [], Object.assign({ shell: true }, opts, { stdio: opts.stdio || ['pipe', 'pipe', 'inherit'] }));
    if (r.error) throw r.error;
    if (r.stderr && r.stderr.length && (!opts.stdio || opts.stdio === 'pipe')) process.stderr.write(r.stderr.toString());
    if (r.status !== 0) {
      var e = new Error('Command failed: ' + command + '\n' + (r.stderr ? r.stderr.toString() : ''));
      e.status = r.status; e.signal = r.signal; e.output = r.output; e.stdout = r.stdout; e.stderr = r.stderr; e.pid = r.pid;
      throw e;
    }
    return r.stdout;
  }
  function execFileSync(file, args, opts) {
    if (!Array.isArray(args)) { opts = args; args = []; }
    var r = spawnSync(file, args, Object.assign({}, opts || {}));
    if (r.error) throw r.error;
    if (r.status !== 0) {
      var e = new Error('Command failed: ' + cmdLine(file, args) + '\n' + (r.stderr ? r.stderr.toString() : ''));
      e.status = r.status; e.signal = r.signal; e.output = r.output; e.stdout = r.stdout; e.stderr = r.stderr;
      throw e;
    }
    return r.stdout;
  }
  __builtinModules.child_process = {
    spawn: spawn, exec: exec, execFile: execFile,
    spawnSync: spawnSync, execSync: execSync, execFileSync: execFileSync, ChildProcess: ChildProcess
  };
})();

// ---- vm, readline, dns: the parts npm's packages load (no network lookups, no terminal) ----
(function () {
  var EE = __builtinModules.events;

  // vm: a context is a realm (its own built-ins, no require or console). Sandbox properties are copied in before each
  // run and the globals the run created are copied back after it. Between runs the sandbox and the context are separate
  // objects, so a closure that writes a global later does not reach the sandbox until the next run.
  var contexts = new WeakMap();   // sandbox -> { realm, global, builtins }
  function vmError(type, msg) { var e = new (globalThis[type] || Error)(msg); return e; }
  function Script(code, opts) {
    this.code = String(code);
    this.filename = (opts && typeof opts === 'object' && opts.filename) || (typeof opts === 'string' ? opts : 'evalmachine.<anonymous>');
  }
  Script.prototype.runInThisContext = function () { return (0, eval)(this.code); };
  Script.prototype.runInContext = function (ctx) { return runInContext(this.code, ctx, this.filename); };
  Script.prototype.runInNewContext = function (sandbox, opts) { return runInNewContext(this.code, sandbox, opts || this.filename); };
  Script.prototype.createCachedData = function () { return Buffer.alloc(0); };
  function createContext(sandbox) {
    if (sandbox === undefined) sandbox = {};
    if (sandbox === null || (typeof sandbox !== 'object' && typeof sandbox !== 'function')) {
      var te = new TypeError('The "contextObject" argument must be of type object'); te.code = 'ERR_INVALID_ARG_TYPE'; throw te;
    }
    if (contexts.has(sandbox)) return sandbox;
    var realm = __vmNewRealm();
    var g = __vmGlobal(realm);
    var builtins = new Set(Object.getOwnPropertyNames(g));
    contexts.set(sandbox, { realm: realm, global: g, builtins: builtins });
    return sandbox;
  }
  function runInContext(code, sandbox, filename) {
    var c = contexts.get(sandbox);
    if (!c) { var te = new TypeError('The "contextifiedObject" argument must be an vm.Context'); te.code = 'ERR_INVALID_ARG_TYPE'; throw te; }
    var g = c.global;
    Object.keys(sandbox).forEach(function (k) { g[k] = sandbox[k]; });
    try {
      return __vmRun(c.realm, String(code), filename);
    } finally {
      Object.getOwnPropertyNames(g).forEach(function (k) {
        if (!c.builtins.has(k)) sandbox[k] = g[k];
      });
    }
  }
  function runInNewContext(code, sandbox, opts) {
    var ctx = sandbox === undefined ? {} : sandbox;
    createContext(ctx);
    return runInContext(code, ctx, typeof opts === 'string' ? opts : opts && opts.filename);
  }
  __builtinModules.vm = {
    Script: Script,
    createContext: createContext,
    isContext: function (o) { return contexts.has(o); },
    runInContext: function (code, ctx, opts) { return runInContext(String(code), ctx, typeof opts === 'string' ? opts : opts && opts.filename); },
    runInNewContext: runInNewContext,
    runInThisContext: function (code, opts) { return new Script(code, opts).runInThisContext(); },
    compileFunction: function (code, params, opts) {
      return Function.apply(null, (params || []).concat([String(code)]));
    },
    measureMemory: function () { return Promise.resolve({ total: { jsMemoryEstimate: 0, jsMemoryRange: [0, 0] } }); },
    constants: { USE_MAIN_CONTEXT_DEFAULT_LOADER: Symbol('USE_MAIN_CONTEXT_DEFAULT_LOADER'), DONT_CONTEXTIFY: Symbol('DONT_CONTEXTIFY') }
  };

  // stdin: fd 0 as a Readable. The native reader starts the first time process.stdin is used.
  var stdinStream = null;
  globalThis.__stdinEvent = function (type, bytes, err) {
    if (!stdinStream) return;
    if (type === 'data') stdinStream.push(Buffer.from(new Uint8Array(bytes)));
    else if (type === 'end') stdinStream.push(null);
    else { var e = new Error('read ' + err); e.code = err; e.syscall = 'read'; e.errno = err; stdinStream.emit('error', e); }
  };
  Object.defineProperty(globalThis.process, 'stdin', {
    configurable: true, enumerable: true,
    get: function () {
      if (!stdinStream) {
        stdinStream = new __builtinModules.stream.Readable({ read: function () {} });
        stdinStream.fd = 0;
        var kind = __stdinStart();
        if (kind === 'tty') stdinStream.isTTY = true;
      }
      return stdinStream;
    }
  });

  // readline: lines from an input stream, with question(), prompt(), line and close events, and for await over the lines.
  // A terminal is not emulated: the lines are read as they come, with no editing or history.
  var Interface = function (input, output, completer, terminal) {
    EE.call(this);
    var opts = input;
    var isOptions = input && typeof input === 'object' && typeof input.on !== 'function' && 'input' in input;
    if (!isOptions) opts = { input: input, output: output, terminal: terminal };
    this.input = opts.input || null;
    this.output = opts.output || null;
    this.terminal = !!opts.terminal;
    this.line = '';
    this.closed = false;
    this._prompt = typeof opts.prompt === 'string' ? opts.prompt : '> ';
    this._buf = '';
    this._questionCb = null;
    this._iter = false; this._queue = []; this._waiters = [];
    var self = this;
    if (this.input) {
      this._onData = function (chunk) { self._data(typeof chunk === 'string' ? chunk : Buffer.from(chunk).toString('utf8')); };
      this._onEnd = function () { self._end(); };
      this.input.on('data', this._onData);
      this.input.on('end', this._onEnd);
    }
  };
  Interface.prototype = Object.create(EE.prototype);
  Interface.prototype.constructor = Interface;
  Interface.prototype._data = function (s) {
    this._buf += s;
    var parts = this._buf.split(/\r\n|\n|\r/);
    this._buf = parts.pop();
    for (var i = 0; i < parts.length && !this.closed; i++) this._line(parts[i]);
  };
  Interface.prototype._end = function () {
    if (this._buf.length && !this.closed) { var l = this._buf; this._buf = ''; this._line(l); }
    this.close();
  };
  Interface.prototype._line = function (l) {
    if (this._iter) {
      if (this._waiters.length) this._waiters.shift()({ value: l, done: false });
      else this._queue.push(l);
    }
    if (this._questionCb) {
      var cb = this._questionCb;
      this._questionCb = null;
      cb(l);
    } else {
      this.emit('line', l);
    }
  };
  Interface.prototype._write = function (s) { if (this.output && typeof this.output.write === 'function') this.output.write(s); };
  Interface.prototype.question = function (query, opts, cb) {
    if (typeof opts === 'function') cb = opts;
    if (this.closed) { var e = new Error('readline was closed'); e.code = 'ERR_USE_AFTER_CLOSE'; throw e; }
    if (this._questionCb) { this.prompt(); return; }
    this._questionCb = cb;
    this._write(String(query));
  };
  Interface.prototype.prompt = function () {
    if (this.closed) { var e = new Error('readline was closed'); e.code = 'ERR_USE_AFTER_CLOSE'; throw e; }
    this._write(this._prompt);
  };
  Interface.prototype.setPrompt = function (p) { this._prompt = String(p); };
  Interface.prototype.getPrompt = function () { return this._prompt; };
  Interface.prototype.write = function (d) {
    if (this.closed) { var e = new Error('readline was closed'); e.code = 'ERR_USE_AFTER_CLOSE'; throw e; }
    if (d !== undefined && d !== null) this._data(String(d));
  };
  Interface.prototype.pause = function () { if (this.input && this.input.pause) this.input.pause(); this.emit('pause'); return this; };
  Interface.prototype.resume = function () { if (this.input && this.input.resume) this.input.resume(); this.emit('resume'); return this; };
  Interface.prototype.close = function () {
    if (this.closed) return;
    this.closed = true;
    if (this.input) { this.input.removeListener('data', this._onData); this.input.removeListener('end', this._onEnd); }
    if (this.input && this.input.pause) this.input.pause();
    this.emit('close');
    var ws = this._waiters; this._waiters = [];
    ws.forEach(function (w) { w({ value: undefined, done: true }); });
  };
  Interface.prototype[Symbol.asyncIterator] = function () {
    var self = this;
    self._iter = true;
    var it = {
      next: function () {
        if (self._queue.length) return Promise.resolve({ value: self._queue.shift(), done: false });
        if (self.closed) return Promise.resolve({ value: undefined, done: true });
        return new Promise(function (res) { self._waiters.push(res); });
      },
      return: function () { self.close(); return Promise.resolve({ value: undefined, done: true }); }
    };
    it[Symbol.asyncIterator] = function () { return this; };
    return it;
  };
  function createInterface(input, output, completer, terminal) { return new Interface(input, output, completer, terminal); }
  __builtinModules.readline = {
    Interface: Interface,
    createInterface: createInterface,
    clearLine: function (s, d, cb) { if (cb) cb(); return true; },
    clearScreenDown: function (s, cb) { if (cb) cb(); return true; },
    cursorTo: function (s, x, y, cb) { if (typeof y === 'function') y(); else if (cb) cb(); return true; },
    moveCursor: function (s, dx, dy, cb) { if (cb) cb(); return true; },
    emitKeypressEvents: function () {}
  };
  // readline/promises: question returns a promise of the answer
  function PInterface(input, output, completer, terminal) { Interface.call(this, input, output, completer, terminal); }
  PInterface.prototype = Object.create(Interface.prototype);
  PInterface.prototype.constructor = PInterface;
  PInterface.prototype.question = function (query, opts) {
    var self = this;
    return new Promise(function (res) { Interface.prototype.question.call(self, query, res); });
  };
  __builtinModules['readline/promises'] = {
    Interface: PInterface,
    createInterface: function (input, output, completer, terminal) { return new PInterface(input, output, completer, terminal); }
  };

  // dns: lookup through uv_getaddrinfo (see the __dnsLookup native). Record queries (resolve4 and the rest) need c-ares,
  // which libuv does not include, so they fail with ENOTSUP.
  var dnsPending = Object.create(null), dnsNext = 1;
  globalThis.__dnsDone = function (id, errName, json) {
    var p = dnsPending[id];
    if (!p) return;
    delete dnsPending[id];
    if (errName) {
      var e = new Error('getaddrinfo ' + errName + ' ' + p.host);
      e.code = errName; e.errno = errName; e.syscall = 'getaddrinfo'; e.hostname = p.host;
      p.cb(e);
    } else {
      p.cb(null, JSON.parse(json));
    }
  };
  function lookupAll(host, family, flags, cb) {
    var id = dnsNext++;
    dnsPending[id] = { host: host, cb: cb };
    var r = __dnsLookup(id, String(host), family | 0, flags | 0);
    if (typeof r === 'string') {
      delete dnsPending[id];
      process.nextTick(function () { var e = new Error('getaddrinfo ' + r + ' ' + host); e.code = r; e.errno = r; e.syscall = 'getaddrinfo'; e.hostname = host; cb(e); });
    }
  }
  function lookup(host, opts, cb) {
    if (typeof opts === 'function') { cb = opts; opts = {}; }
    if (typeof opts === 'number') opts = { family: opts };
    opts = opts || {};
    var family = opts.family === 'IPv4' ? 4 : opts.family === 'IPv6' ? 6 : (opts.family | 0);
    var flags = (opts.hints | 0);
    lookupAll(host, family, flags, function (e, list) {
      if (e) return cb(e);
      if (opts.all) return cb(null, list.map(function (x) { return { address: x[0], family: x[1] }; }));
      if (!list.length) { var ne = new Error('getaddrinfo ENOTFOUND ' + host); ne.code = 'ENOTFOUND'; ne.errno = 'ENOTFOUND'; ne.syscall = 'getaddrinfo'; ne.hostname = host; return cb(ne); }
      cb(null, list[0][0], list[0][1]);
    });
  }
  function resolve(host, rrtype, cb) {
    if (typeof rrtype === 'function') cb = rrtype;
    process.nextTick(function () { var e = new Error('queryA ENOTSUP ' + host); e.code = 'ENOTSUP'; cb(e); });
  }
  __builtinModules.dns = {
    lookup: lookup, resolve: resolve,
    ADDRCONFIG: 32, V4MAPPED: 8, ALL: 16,
    promises: {
      lookup: function (host, opts) { return new Promise(function (res, rej) { lookup(host, opts, function (e, a, f) { if (e) rej(e); else if (Array.isArray(a)) res(a); else res({ address: a, family: f }); }); }); }
    }
  };

})();

// ---- net, http, https, tls over the libuv TCP natives and the streaming HTTP/1 parser ----
(function () {
  var EE = __builtinModules.events;
  var stream = __builtinModules.stream;
  var objs = Object.create(null);    // native id -> Socket or Server
  var parsers = Object.create(null); // parser id -> { fn(type, a, b) }

  function codeError(name, extra) {
    var e = new Error(name); e.code = name; e.errno = name; e.syscall = extra || 'connect';
    return e;
  }
  function isIP(s) {
    s = String(s);
    if (/^(25[0-5]|2[0-4]\d|1?\d?\d)(\.(25[0-5]|2[0-4]\d|1?\d?\d)){3}$/.test(s)) return 4;
    if (s.indexOf(':') >= 0 && /^[0-9a-fA-F:.]+$/.test(s)) return 6;
    return 0;
  }

  // ---- Socket ----
  function Socket(id) {
    EE.call(this);
    this._id = id; this._enc = null; this.destroyed = false; this.connecting = false;
    this._tlsMode = false; this._tlsSecure = false; this._tlsQueue = []; this._tls = 0; this._tlsClient = null;
    this.readable = true; this.writable = true; this.bytesWritten = 0;
    this.remoteAddress = undefined; this.remotePort = undefined;
    objs[id] = this;
  }
  Socket.prototype = Object.create(EE.prototype);
  Socket.prototype.constructor = Socket;
  Socket.prototype.setEncoding = function (enc) { this._enc = enc || 'utf8'; return this; };
  Socket.prototype.setNoDelay = function () { return this; };
  Socket.prototype.setKeepAlive = function () { return this; };
  Socket.prototype.setTimeout = function () { return this; };
  Socket.prototype.ref = function () { return this; };
  Socket.prototype.unref = function () { return this; };
  Socket.prototype.write = function (chunk, enc, cb) {
    if (typeof enc === 'function') { cb = enc; enc = undefined; }
    if (this.destroyed || !this.writable) { var e = new Error('This socket has been ended by the other party'); e.code = 'EPIPE'; if (cb) process.nextTick(function () { cb(e); }); return false; }
    var b = typeof chunk === 'string' ? Buffer.from(chunk, enc) : Buffer.from(chunk);
    this.bytesWritten += b.length;
    if (this._tlsMode) {
      if (this._tlsSecure) __tlsWrite(this._tls, b); else this._tlsQueue.push({ data: b });
    } else {
      __netWrite(this._id, b);
    }
    if (cb) process.nextTick(cb);
    return true;
  };
  Socket.prototype.end = function (chunk, enc, cb) {
    if (typeof chunk === 'function') { cb = chunk; chunk = undefined; }
    if (typeof enc === 'function') { cb = enc; enc = undefined; }
    if (chunk !== undefined && chunk !== null) this.write(chunk, enc);
    if (this.writable && !this.destroyed) {
      this.writable = false;
      if (this._tlsMode && !this._tlsSecure) this._tlsQueue.push({ end: true });
      else this._finishWrite();
    }
    if (cb) this.once('finish', cb);
    var self = this;
    process.nextTick(function () { self.emit('finish'); if (!self.readable) self.destroy(); });
    return this;
  };
  Socket.prototype._finishWrite = function () {
    if (this._tlsMode) __tlsEnd(this._tls);
    __netEnd(this._id);
  };
  Socket.prototype.destroy = function (err) {
    if (this.destroyed) return this;
    this.destroyed = true; this.readable = false; this.writable = false;
    if (this._tls) { __tlsFree(this._tls); this._tls = 0; }
    __netClose(this._id);
    var self = this;
    process.nextTick(function () {
      if (err) self.emit('error', err);
      self.emit('close', !!err);
    });
    return this;
  };
  Socket.prototype.address = function () {
    var a = JSON.parse(__netAddress(this._id) || 'null');
    return a || {};
  };
  Socket.prototype._onData = function (ab) {
    var b = Buffer.from(new Uint8Array(ab));
    this.emit('data', this._enc ? b.toString(this._enc) : b);
  };
  Socket.prototype._onEvent = function (type, a) {
    if (type === 'connect') {
      this.connecting = false;
      this.remoteAddress = '127.0.0.1'; this.remotePort = this._port;
      if (this._tlsClient) { var o = this._tlsClient; this._tlsClient = null; this._startTls(false, o); return; }
      this.emit('connect'); this.emit('ready');
    } else if (type === 'data') {
      if (this._tls) __tlsFeed(this._tls, a); else this._onData(a);
    } else if (type === 'end') {
      if (this._tlsMode) { this._onTls('end'); return; }
      this.readable = false;
      this.emit('end');
      if (!this.writable) this.destroy();
      else { var self = this; this.once('finish', function () { self.destroy(); }); }
    } else if (type === 'error') {
      this.connecting = false;
      this.destroy(codeError(a));
    }
  };
  Socket.prototype._startTls = function (server, o) {
    o = o || {};
    this._isServer = server;
    var name = server ? '' : (o.servername || o.host || '');
    var verify = server ? false : o.rejectUnauthorized !== false;
    var r = __tlsCreate(this._id, server, name, verify, pemOf(o.ca), pemOf(o.cert), pemOf(o.key));
    if (typeof r === 'string') { var e = new Error(r); e.code = 'ERR_TLS_CERT'; this.destroy(e); return; }
    this._tls = r;
    tlsObjs[r] = this;
    if (!server) __tlsFeed(r, new Uint8Array(0));   // sends the ClientHello
  };
  Socket.prototype._onTls = function (type, a, b) {
    if (type === 'secure') {
      this._tlsSecure = true;
      var info = JSON.parse(__tlsInfo(this._tls));
      this.authorized = info.authorized; this.authorizationError = info.authorizationError;
      this.encrypted = true; this.alpnProtocol = false;
      this._tlsInfo = info;
      var q = this._tlsQueue; this._tlsQueue = [];
      for (var i = 0; i < q.length; i++) { if (q[i].end) this._finishWrite(); else __tlsWrite(this._tls, q[i].data); }
      this.emit(this._isServer ? 'secure' : 'secureConnect');
    } else if (type === 'data') {
      this._onData(a);
    } else if (type === 'end') {
      this.readable = false;
      this.emit('end');
      if (!this.writable) this.destroy();
      else { var self = this; this.once('finish', function () { self.destroy(); }); }
    } else if (type === 'error') {
      this.connecting = false;
      var err = new Error(a); err.code = b || 'EPROTO';
      this.destroy(err);
    }
  };
  Socket.prototype.connect = function (port, host, cb) {
    return connectSocket(this, port, host, cb);
  };

  function connectSocket(sock, port, host, cb) {
    host = host || 'localhost';
    if (typeof cb === 'function') sock.once('connect', cb);
    sock._port = port;
    var id = __netConnect(host === 'localhost' ? 'localhost' : host, port | 0);
    if (typeof id === 'string') {
      process.nextTick(function () { sock.emit('error', codeError(id, 'getaddrinfo')); sock.destroy(); });
      return sock;
    }
    // the socket registered itself under a fresh id: re-key it to the native id
    delete objs[sock._id];
    sock._id = id; objs[id] = sock; sock.connecting = true;
    return sock;
  }
  function createConnection(port, host, cb) {
    if (port !== null && typeof port === 'object') { var o = port; cb = host; port = o.port; host = o.host; }
    var sock = new Socket(-1);
    delete objs[-1];
    sock.connecting = true;
    // connect is called on the next turn so that listeners added after this call still see the events
    process.nextTick(function () { connectSocket(sock, port, typeof host === 'string' ? host : 'localhost', cb); });
    return sock;
  }

  // ---- Server ----
  function Server(opts, handler) {
    EE.call(this);
    if (typeof opts === 'function') { handler = opts; opts = {}; }
    this._id = null; this.listening = false; this._opts = opts || {};
    if (handler) this.on('connection', handler);
  }
  Server.prototype = Object.create(EE.prototype);
  Server.prototype.constructor = Server;
  Server.prototype.listen = function (port, host, cb) {
    if (port !== null && typeof port === 'object') { var o = port; cb = host; port = o.port; host = o.host; }
    if (typeof host === 'function') { cb = host; host = undefined; }
    if (typeof port === 'function') { cb = port; port = 0; }
    host = host === undefined || host === '::' || host === '0.0.0.0' ? '0.0.0.0' : host;
    if (cb) this.once('listening', cb);
    var id = __netListen(host === 'localhost' ? '127.0.0.1' : host, (port | 0));
    var self = this;
    if (typeof id === 'string') {
      process.nextTick(function () { self.emit('error', codeError(id, 'listen')); });
      return this;
    }
    this._id = id; objs[id] = this; this.listening = true;
    process.nextTick(function () { self.emit('listening'); });
    return this;
  };
  Server.prototype.address = function () {
    if (this._id === null || !this.listening) return null;
    return JSON.parse(__netAddress(this._id) || 'null');
  };
  Server.prototype.close = function (cb) {
    if (cb) this.once('close', cb);
    if (this._id !== null && this.listening) { __netClose(this._id); this.listening = false; }
    var self = this;
    process.nextTick(function () { self.emit('close'); });
    return this;
  };
  Server.prototype.ref = function () { return this; };
  Server.prototype.unref = function () { return this; };
  Server.prototype._onEvent = function (type, a) {
    if (type === 'accept') {
      var s = this._tlsOpts ? new TLSSocket(a, this._tlsOpts) : new Socket(a);
      if (this._tlsOpts) s._startTls(true, this._tlsOpts);
      this.emit('connection', s);
    } else if (type === 'error') {
      this.emit('error', codeError(a, 'listen'));
    }
  };

  globalThis.__netEvent = function (id, type, a, b) {
    var o = objs[id];
    if (!o) return;
    o._onEvent(type, a, b);
  };

  var net = {
    Socket: Socket, Server: Server,
    createServer: function (opts, handler) { return new Server(opts, handler); },
    connect: createConnection, createConnection: createConnection,
    isIP: isIP,
    isIPv4: function (s) { return isIP(s) === 4; },
    isIPv6: function (s) { return isIP(s) === 6; }
  };
  __builtinModules.net = net;

  // ---- tls: TLSSocket is a Socket in TLS mode (see Socket.prototype._onTls); the handshake runs in the native side
  var tlsObjs = Object.create(null);
  globalThis.__tlsEvent = function (id, type, a, b) {
    var s = tlsObjs[id];
    if (!s) return;
    s._onTls(type, a, b);
  };
  function pemOf(v) {
    if (v === undefined || v === null) return undefined;
    if (Array.isArray(v)) return v.map(function (x) { return pemOf(x); }).join('\n');
    if (typeof v === 'string') return v;
    return Buffer.from(v).toString('utf8');
  }
  function TLSSocket(id, opts) {
    Socket.call(this, id);
    this._tlsMode = true; this._tlsOpts = opts || {};
    this.encrypted = true; this.authorized = false; this.authorizationError = null;
  }
  TLSSocket.prototype = Object.create(Socket.prototype);
  TLSSocket.prototype.constructor = TLSSocket;
  TLSSocket.prototype.getPeerCertificate = function () {
    var i = this._tlsInfo;
    return i ? { subject: i.subject, issuer: i.issuer } : {};
  };
  TLSSocket.prototype.getProtocol = function () { return this._tlsInfo ? this._tlsInfo.protocol : null; };
  TLSSocket.prototype.getCipher = function () { return this._tlsInfo ? { name: this._tlsInfo.cipher } : null; };
  TLSSocket.prototype.setServername = function () {};

  function tlsConnect(args) {
    args = Array.prototype.slice.call(args);
    var cb = typeof args[args.length - 1] === 'function' ? args.pop() : undefined;
    var port, host, o = {};
    if (args[0] !== null && typeof args[0] === 'object') {
      o = Object.assign({}, args[0]);
      port = o.port;
    } else {
      port = args[0];
      if (typeof args[1] === 'string') { host = args[1]; if (args[2] && typeof args[2] === 'object') o = Object.assign({}, args[2]); }
      else if (args[1] && typeof args[1] === 'object') o = Object.assign({}, args[1]);
    }
    host = host || o.host || 'localhost';
    o.host = host; o.port = port;
    var sock = new TLSSocket(-1, o);
    delete objs[-1];
    if (cb) sock.once('secureConnect', cb);
    sock.connecting = true;
    sock._tlsClient = o;
    process.nextTick(function () { connectSocket(sock, port, host); });
    return sock;
  }
  function TLSServer(opts, handler) {
    Server.call(this, opts, handler);
    this._tlsOpts = typeof opts === 'function' || !opts ? {} : opts;
  }
  TLSServer.prototype = Object.create(Server.prototype);
  TLSServer.prototype.constructor = TLSServer;

  var tlsmod = {
    connect: function () { return tlsConnect(arguments); },
    createServer: function (opts, handler) { return new TLSServer(opts, handler); },
    createSecureContext: function (o) { return { options: o || {}, context: {} }; },
    TLSSocket: TLSSocket, Server: TLSServer,
    DEFAULT_MIN_VERSION: 'TLSv1.2', DEFAULT_MAX_VERSION: 'TLSv1.3'
  };
  __builtinModules.tls = tlsmod;

  // ---- http ----
  var STATUS_CODES_HOLDER;
  var STATUS_CODES = {"100":"Continue","101":"Switching Protocols","102":"Processing","103":"Early Hints","200":"OK","201":"Created","202":"Accepted","203":"Non-Authoritative Information","204":"No Content","205":"Reset Content","206":"Partial Content","207":"Multi-Status","208":"Already Reported","226":"IM Used","300":"Multiple Choices","301":"Moved Permanently","302":"Found","303":"See Other","304":"Not Modified","305":"Use Proxy","307":"Temporary Redirect","308":"Permanent Redirect","400":"Bad Request","401":"Unauthorized","402":"Payment Required","403":"Forbidden","404":"Not Found","405":"Method Not Allowed","406":"Not Acceptable","407":"Proxy Authentication Required","408":"Request Timeout","409":"Conflict","410":"Gone","411":"Length Required","412":"Precondition Failed","413":"Payload Too Large","414":"URI Too Long","415":"Unsupported Media Type","416":"Range Not Satisfiable","417":"Expectation Failed","418":"I'm a Teapot","421":"Misdirected Request","422":"Unprocessable Entity","423":"Locked","424":"Failed Dependency","425":"Too Early","426":"Upgrade Required","428":"Precondition Required","429":"Too Many Requests","431":"Request Header Fields Too Large","451":"Unavailable For Legal Reasons","500":"Internal Server Error","501":"Not Implemented","502":"Bad Gateway","503":"Service Unavailable","504":"Gateway Timeout","505":"HTTP Version Not Supported","506":"Variant Also Negotiates","507":"Insufficient Storage","508":"Loop Detected","509":"Bandwidth Limit Exceeded","510":"Not Extended","511":"Network Authentication Required"};
  var METHODS = ["ACL","BIND","CHECKOUT","CONNECT","COPY","DELETE","GET","HEAD","LINK","LOCK","M-SEARCH","MERGE","MKACTIVITY","MKCALENDAR","MKCOL","MOVE","NOTIFY","OPTIONS","PATCH","POST","PROPFIND","PROPPATCH","PURGE","PUT","QUERY","REBIND","REPORT","SEARCH","SOURCE","SUBSCRIBE","TRACE","UNBIND","UNLINK","UNLOCK","UNSUBSCRIBE"];
  

  function IncomingMessage(socket) {
    stream.Readable.call(this, { read: function () {} });
    this.socket = socket; this.connection = socket;
    this.headers = {}; this.rawHeaders = []; this.complete = false;
    this.method = null; this.url = ''; this.httpVersion = '1.1';
    this.statusCode = null; this.statusMessage = null;
  }
  IncomingMessage.prototype = Object.create(stream.Readable.prototype);
  IncomingMessage.prototype.constructor = IncomingMessage;

  function headerKey(n) { return String(n).toLowerCase(); }
  function setHeaders(h, list) {
    list.forEach(function (kv) {
      var k = headerKey(kv[0]), v = kv[1];
      if (h[k] === undefined) h[k] = v;
      else if (k === 'set-cookie') h[k] = [].concat(h[k], v);
      else h[k] = h[k] + ', ' + v;
    });
  }

  function OutgoingMessage() {
    EE.call(this);
    this._hdr = {};   // lowercase name -> { name, value }
    this.headersSent = false; this.finished = false; this._chunked = false;
  }
  OutgoingMessage.prototype = Object.create(EE.prototype);
  OutgoingMessage.prototype.constructor = OutgoingMessage;
  OutgoingMessage.prototype.setHeader = function (name, value) { this._hdr[headerKey(name)] = { name: String(name), value: value }; return this; };
  OutgoingMessage.prototype.getHeader = function (name) { var e = this._hdr[headerKey(name)]; return e ? e.value : undefined; };
  OutgoingMessage.prototype.hasHeader = function (name) { return this._hdr[headerKey(name)] !== undefined; };
  OutgoingMessage.prototype.removeHeader = function (name) { delete this._hdr[headerKey(name)]; };
  OutgoingMessage.prototype.getHeaders = function () { var o = {}; Object.keys(this._hdr).forEach(function (k) { o[k] = this._hdr[k].value; }, this); return o; };
  OutgoingMessage.prototype.getHeaderNames = function () { return Object.keys(this._hdr); };
  OutgoingMessage.prototype._headBlock = function () {
    var lines = [];
    var self = this;
    Object.keys(this._hdr).forEach(function (k) { lines.push(self._hdr[k].name + ': ' + self._hdr[k].value); });
    return lines;
  };

  function ServerResponse(socket) {
    OutgoingMessage.call(this);
    this.socket = socket; this.connection = socket;
    this.statusCode = 200; this.statusMessage = undefined;
  }
  ServerResponse.prototype = Object.create(OutgoingMessage.prototype);
  ServerResponse.prototype.constructor = ServerResponse;
  ServerResponse.prototype.writeHead = function (code, msg, headers) {
    if (typeof msg !== 'string') { headers = msg; msg = undefined; }
    this.statusCode = code | 0;
    this.statusMessage = msg || STATUS_CODES[this.statusCode] || 'unknown';
    if (headers) Object.keys(headers).forEach(function (k) { this.setHeader(k, headers[k]); }, this);
    return this;
  };
  ServerResponse.prototype._sendHead = function (chunked) {
    if (this.headersSent) return;
    this.headersSent = true;
    this._chunked = chunked;
    if (chunked) this.setHeader('Transfer-Encoding', 'chunked');
    this.setHeader('Connection', 'close');
    var status = this.statusMessage || STATUS_CODES[this.statusCode] || 'unknown';
    var head = 'HTTP/1.1 ' + this.statusCode + ' ' + status + '\r\n' + this._headBlock().join('\r\n') + '\r\n\r\n';
    this.socket.write(head);
  };
  ServerResponse.prototype.write = function (chunk, enc, cb) {
    if (typeof enc === 'function') { cb = enc; enc = undefined; }
    if (!this.headersSent) this._sendHead(!this.hasHeader('content-length'));
    var b = typeof chunk === 'string' ? Buffer.from(chunk, enc) : Buffer.from(chunk);
    if (this._chunked) {
      if (b.length === 0) return true;
      this.socket.write(b.length.toString(16) + '\r\n');
      this.socket.write(b);
      this.socket.write('\r\n');
    } else {
      this.socket.write(b);
    }
    if (cb) process.nextTick(cb);
    return true;
  };
  ServerResponse.prototype.end = function (chunk, enc, cb) {
    if (typeof chunk === 'function') { cb = chunk; chunk = undefined; }
    if (typeof enc === 'function') { cb = enc; enc = undefined; }
    if (chunk !== undefined && chunk !== null) {
      if (!this.headersSent && !this.hasHeader('content-length') && !this.hasHeader('transfer-encoding')) {
        this.setHeader('Content-Length', Buffer.from(chunk, enc).length);
      }
      this.write(chunk, enc);
    } else if (!this.headersSent) {
      this.setHeader('Content-Length', 0);
    }
    if (!this.headersSent) this._sendHead(false);
    if (this._chunked) this.socket.write('0\r\n\r\n');
    this.finished = true;
    this.socket.end();
    var self = this;
    process.nextTick(function () { self.emit('finish'); if (cb) cb(); });
    return this;
  };

  // ---- server side: one request per connection (Connection: close), parsed by the native streaming parser ----
  var serverState = Object.create(null);
  function Server_http(opts, handler) {
    if (typeof opts === 'function') { handler = opts; opts = {}; }
    Server.call(this, opts, undefined);
    if (handler) this.on('request', handler);
    this.on('connection', onConnection.bind(null, this));
  }
  Server_http.prototype = Object.create(Server.prototype);
  Server_http.prototype.constructor = Server_http;

  function onConnection(server, sock) {
    var pid = __httpNew(false);
    var st = serverState[pid] = { sock: sock, req: null, res: null, pid: pid };
    sock.on('data', function (d) { __httpFeed(pid, d); });
    var done = function () { if (serverState[pid]) { delete serverState[pid]; __httpFree(pid); } };
    sock.on('end', done);
    sock.on('close', done);
    sock.on('error', done);
    st.server = server;
  }
  globalThis.__httpEvent = function (pid, type, a) {
    var st = serverState[pid] || clientState[pid];
    if (!st) return;
    if (st.kind === 'client') return clientEvent(st, type, a);
    if (type === 'headers') {
      var info = JSON.parse(a);
      var req = new IncomingMessage(st.sock);
      req.method = info.method; req.url = info.url; req.httpVersion = info.httpVersion;
      req.rawHeaders = [].concat.apply([], info.headers);
      setHeaders(req.headers, info.headers);
      var res = new ServerResponse(st.sock);
      st.req = req; st.res = res;
      st.server.emit('request', req, res);
    } else if (type === 'body') {
      if (st.req) st.req.push(Buffer.from(new Uint8Array(a)));
    } else if (type === 'complete') {
      if (st.req) { st.req.complete = true; st.req.push(null); }
    } else if (type === 'error') {
      st.sock.end('HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n');
    }
  };

  // ---- client side ----
  var clientState = Object.create(null);
  function clientEvent(st, type, a) {
    var req = st.req;
    if (type === 'headers') {
      var info = JSON.parse(a);
      var res = new IncomingMessage(st.sock);
      res.statusCode = info.status; res.statusMessage = info.statusText;
      res.httpVersion = info.httpVersion; res.method = req.method; res.url = req.path;
      res.rawHeaders = [].concat.apply([], info.headers);
      setHeaders(res.headers, info.headers);
      st.res = res;
      req.res = res;
      req.emit('response', res);
    } else if (type === 'body') {
      if (st.res) st.res.push(Buffer.from(new Uint8Array(a)));
    } else if (type === 'complete') {
      if (st.res) { st.res.complete = true; st.res.push(null); }
      req._finish();
      st.sock.destroy();
    } else if (type === 'error') {
      req.emit('error', codeError(a, 'parse'));
    }
  }
  function ClientRequest(opts, cb) {
    OutgoingMessage.call(this);
    this.method = (opts.method || 'GET').toUpperCase();
    this.path = opts.path || '/';
    this.host = opts.hostname || opts.host || 'localhost';
    this.port = opts.port || 80;
    this.agent = opts.agent || null;
    this._body = []; this._started = false; this.aborted = false; this.res = null;
    if (opts.headers) Object.keys(opts.headers).forEach(function (k) { this.setHeader(k, opts.headers[k]); }, this);
    if (cb) this.once('response', cb);
  }
  ClientRequest.prototype = Object.create(OutgoingMessage.prototype);
  ClientRequest.prototype.constructor = ClientRequest;
  ClientRequest.prototype.write = function (chunk, enc, cb) {
    if (typeof enc === 'function') { cb = enc; enc = undefined; }
    this._body.push(typeof chunk === 'string' ? Buffer.from(chunk, enc) : Buffer.from(chunk));
    if (cb) process.nextTick(cb);
    return true;
  };
  ClientRequest.prototype.end = function (chunk, enc, cb) {
    if (typeof chunk === 'function') { cb = chunk; chunk = undefined; }
    if (typeof enc === 'function') { cb = enc; enc = undefined; }
    if (chunk !== undefined && chunk !== null) this.write(chunk, enc);
    this.finished = true;
    if (cb) this.once('finish', cb);
    this._start();
    return this;
  };
  ClientRequest.prototype._finish = function () { this.emit('finish'); };
  ClientRequest.prototype.abort = function () { this.aborted = true; if (this.socket) this.socket.destroy(); };
  ClientRequest.prototype.destroy = function (err) { if (this.socket) this.socket.destroy(err); return this; };
  ClientRequest.prototype._start = function () {
    if (this._started) return;
    this._started = true;
    var self = this;
    var body = Buffer.concat(this._body);
    var sock = this._secure
      ? tlsmod.connect(Object.assign({}, this._tlsOpts, { host: this.host, port: this.port }))
      : net.connect(this.port, this.host);
    this.socket = sock;
    var pid = __httpNew(true);
    var st = clientState[pid] = { kind: 'client', sock: sock, req: this, res: null, pid: pid };
    sock.on(this._secure ? 'secureConnect' : 'connect', function () {
      var hasHost = self.hasHeader('host');
      if (!hasHost) self.setHeader('Host', self.host + (self.port === (self._secure ? 443 : 80) ? '' : ':' + self.port));
      if (body.length && !self.hasHeader('content-length')) self.setHeader('Content-Length', body.length);
      if (!self.hasHeader('connection')) self.setHeader('Connection', 'close');
      var head = self.method + ' ' + self.path + ' HTTP/1.1\r\n' + self._headBlock().join('\r\n') + '\r\n\r\n';
      sock.write(head);
      if (body.length) sock.write(body);
    });
    sock.on('data', function (d) { __httpFeed(pid, d); });
    sock.on('end', function () { __httpFeed(pid, Buffer.alloc(0)); });
    sock.on('close', function () { if (clientState[pid]) { delete clientState[pid]; __httpFree(pid); } sock.destroy(); });
    sock.on('error', function (e) { self.emit('error', e); });
  };

  function parseTarget(input, options) {
    var opts;
    if (typeof input === 'string' || (input && typeof input.href === 'string')) {
      var u = new URL(String(input.href || input));
      var secure = u.protocol === 'https:';
      opts = { protocol: u.protocol, hostname: u.hostname, port: u.port || (secure ? 443 : 80), path: u.pathname + u.search };
      if (typeof options === 'object' && options !== null && typeof options !== 'function') Object.assign(opts, options);
    } else {
      opts = Object.assign({}, input);
    }
    return opts;
  }
  function makeRequest(input, options, cb, secureDefault) {
    if (typeof options === 'function') { cb = options; options = undefined; }
    var opts = parseTarget(input, options);
    var proto = opts.protocol || (secureDefault ? 'https:' : 'http:');
    if (proto !== 'http:' && proto !== 'https:') {
      var e = new Error('Protocol "' + proto + '" not supported. Expected "' + (secureDefault ? 'https:' : 'http:') + '"'); e.code = 'ERR_INVALID_PROTOCOL'; throw e;
    }
    var secure = proto === 'https:';
    if (opts.port === undefined) opts.port = secure ? 443 : 80;
    if (opts.hostname === undefined && opts.host !== undefined) opts.hostname = opts.host;
    var req = new ClientRequest(opts, cb);
    req._secure = secure;
    req._tlsOpts = opts;
    return req;
  }
  function request(input, options, cb) { return makeRequest(input, options, cb, false); }
  function get(input, options, cb) {
    var req = request(input, options, cb);
    req.end();
    return req;
  }
  function Agent(opts) { EE.call(this); this.options = opts || {}; this.maxSockets = Infinity; this.keepAlive = false; }
  Agent.prototype = Object.create(EE.prototype);
  Agent.prototype.constructor = Agent;
  Agent.prototype.destroy = function () {};

  var http = {
    STATUS_CODES: STATUS_CODES, METHODS: METHODS,
    Server: Server_http, IncomingMessage: IncomingMessage, ServerResponse: ServerResponse,
    OutgoingMessage: OutgoingMessage, ClientRequest: ClientRequest, Agent: Agent,
    globalAgent: new Agent(),
    createServer: function (opts, handler) { return new Server_http(opts, handler); },
    request: request, get: get,
    validateHeaderName: function (n) { if (!/^[\^_`a-zA-Z\-0-9!#$%&'*+.|~]+$/.test(String(n))) { var e = new TypeError('Header name must be a valid HTTP token ["' + n + '"]'); e.code = 'ERR_INVALID_HTTP_TOKEN'; throw e; } },
    maxHeaderSize: 16384
  };
  __builtinModules.http = http;

  // https: the same requests and servers over TLS
  __builtinModules.https = {
    Agent: Agent, globalAgent: http.globalAgent,
    request: function (input, options, cb) { return makeRequest(input, options, cb, true); },
    get: function (input, options, cb) { var r = makeRequest(input, options, cb, true); r.end(); return r; },
    createServer: function (opts, handler) {
      var s = new Server_http(opts, handler);
      s._tlsOpts = typeof opts === 'function' || !opts ? {} : opts;
      return s;
    }
  };
})();

// ---- querystring and http2 (http2 is only its constants table: no HTTP/2 transport is linked) ----
var H2_CONSTANTS = {"HTTP2_HEADER_ACCEPT":"accept","HTTP2_HEADER_ACCEPT_CHARSET":"accept-charset","HTTP2_HEADER_ACCEPT_ENCODING":"accept-encoding","HTTP2_HEADER_ACCEPT_LANGUAGE":"accept-language","HTTP2_HEADER_ACCEPT_RANGES":"accept-ranges","HTTP2_HEADER_ACCESS_CONTROL_ALLOW_CREDENTIALS":"access-control-allow-credentials","HTTP2_HEADER_ACCESS_CONTROL_ALLOW_HEADERS":"access-control-allow-headers","HTTP2_HEADER_ACCESS_CONTROL_ALLOW_METHODS":"access-control-allow-methods","HTTP2_HEADER_ACCESS_CONTROL_ALLOW_ORIGIN":"access-control-allow-origin","HTTP2_HEADER_ACCESS_CONTROL_EXPOSE_HEADERS":"access-control-expose-headers","HTTP2_HEADER_ACCESS_CONTROL_MAX_AGE":"access-control-max-age","HTTP2_HEADER_ACCESS_CONTROL_REQUEST_HEADERS":"access-control-request-headers","HTTP2_HEADER_ACCESS_CONTROL_REQUEST_METHOD":"access-control-request-method","HTTP2_HEADER_AGE":"age","HTTP2_HEADER_ALLOW":"allow","HTTP2_HEADER_ALT_SVC":"alt-svc","HTTP2_HEADER_AUTHORITY":":authority","HTTP2_HEADER_AUTHORIZATION":"authorization","HTTP2_HEADER_CACHE_CONTROL":"cache-control","HTTP2_HEADER_CONNECTION":"connection","HTTP2_HEADER_CONTENT_DISPOSITION":"content-disposition","HTTP2_HEADER_CONTENT_ENCODING":"content-encoding","HTTP2_HEADER_CONTENT_LANGUAGE":"content-language","HTTP2_HEADER_CONTENT_LENGTH":"content-length","HTTP2_HEADER_CONTENT_LOCATION":"content-location","HTTP2_HEADER_CONTENT_MD5":"content-md5","HTTP2_HEADER_CONTENT_RANGE":"content-range","HTTP2_HEADER_CONTENT_SECURITY_POLICY":"content-security-policy","HTTP2_HEADER_CONTENT_TYPE":"content-type","HTTP2_HEADER_COOKIE":"cookie","HTTP2_HEADER_DATE":"date","HTTP2_HEADER_DNT":"dnt","HTTP2_HEADER_EARLY_DATA":"early-data","HTTP2_HEADER_ETAG":"etag","HTTP2_HEADER_EXPECT":"expect","HTTP2_HEADER_EXPECT_CT":"expect-ct","HTTP2_HEADER_EXPIRES":"expires","HTTP2_HEADER_FORWARDED":"forwarded","HTTP2_HEADER_FROM":"from","HTTP2_HEADER_HOST":"host","HTTP2_HEADER_HTTP2_SETTINGS":"http2-settings","HTTP2_HEADER_IF_MATCH":"if-match","HTTP2_HEADER_IF_MODIFIED_SINCE":"if-modified-since","HTTP2_HEADER_IF_NONE_MATCH":"if-none-match","HTTP2_HEADER_IF_RANGE":"if-range","HTTP2_HEADER_IF_UNMODIFIED_SINCE":"if-unmodified-since","HTTP2_HEADER_KEEP_ALIVE":"keep-alive","HTTP2_HEADER_LAST_MODIFIED":"last-modified","HTTP2_HEADER_LINK":"link","HTTP2_HEADER_LOCATION":"location","HTTP2_HEADER_MAX_FORWARDS":"max-forwards","HTTP2_HEADER_METHOD":":method","HTTP2_HEADER_ORIGIN":"origin","HTTP2_HEADER_PATH":":path","HTTP2_HEADER_PREFER":"prefer","HTTP2_HEADER_PRIORITY":"priority","HTTP2_HEADER_PROTOCOL":":protocol","HTTP2_HEADER_PROXY_AUTHENTICATE":"proxy-authenticate","HTTP2_HEADER_PROXY_AUTHORIZATION":"proxy-authorization","HTTP2_HEADER_PROXY_CONNECTION":"proxy-connection","HTTP2_HEADER_PURPOSE":"purpose","HTTP2_HEADER_RANGE":"range","HTTP2_HEADER_REFERER":"referer","HTTP2_HEADER_REFRESH":"refresh","HTTP2_HEADER_RETRY_AFTER":"retry-after","HTTP2_HEADER_SCHEME":":scheme","HTTP2_HEADER_SERVER":"server","HTTP2_HEADER_SET_COOKIE":"set-cookie","HTTP2_HEADER_STATUS":":status","HTTP2_HEADER_STRICT_TRANSPORT_SECURITY":"strict-transport-security","HTTP2_HEADER_TE":"te","HTTP2_HEADER_TIMING_ALLOW_ORIGIN":"timing-allow-origin","HTTP2_HEADER_TK":"tk","HTTP2_HEADER_TRAILER":"trailer","HTTP2_HEADER_TRANSFER_ENCODING":"transfer-encoding","HTTP2_HEADER_UPGRADE":"upgrade","HTTP2_HEADER_UPGRADE_INSECURE_REQUESTS":"upgrade-insecure-requests","HTTP2_HEADER_USER_AGENT":"user-agent","HTTP2_HEADER_VARY":"vary","HTTP2_HEADER_VIA":"via","HTTP2_HEADER_WARNING":"warning","HTTP2_HEADER_WWW_AUTHENTICATE":"www-authenticate","HTTP2_HEADER_X_CONTENT_TYPE_OPTIONS":"x-content-type-options","HTTP2_HEADER_X_FORWARDED_FOR":"x-forwarded-for","HTTP2_HEADER_X_FRAME_OPTIONS":"x-frame-options","HTTP2_HEADER_X_XSS_PROTECTION":"x-xss-protection","HTTP_STATUS_ACCEPTED":202,"HTTP_STATUS_ALREADY_REPORTED":208,"HTTP_STATUS_BAD_GATEWAY":502,"HTTP_STATUS_BAD_REQUEST":400,"HTTP_STATUS_BANDWIDTH_LIMIT_EXCEEDED":509,"HTTP_STATUS_CONFLICT":409,"HTTP_STATUS_CONTINUE":100,"HTTP_STATUS_CREATED":201,"HTTP_STATUS_EARLY_HINTS":103,"HTTP_STATUS_EXPECTATION_FAILED":417,"HTTP_STATUS_FAILED_DEPENDENCY":424,"HTTP_STATUS_FORBIDDEN":403,"HTTP_STATUS_FOUND":302,"HTTP_STATUS_GATEWAY_TIMEOUT":504,"HTTP_STATUS_GONE":410,"HTTP_STATUS_HTTP_VERSION_NOT_SUPPORTED":505,"HTTP_STATUS_IM_USED":226,"HTTP_STATUS_INSUFFICIENT_STORAGE":507,"HTTP_STATUS_INTERNAL_SERVER_ERROR":500,"HTTP_STATUS_LENGTH_REQUIRED":411,"HTTP_STATUS_LOCKED":423,"HTTP_STATUS_LOOP_DETECTED":508,"HTTP_STATUS_METHOD_NOT_ALLOWED":405,"HTTP_STATUS_MISDIRECTED_REQUEST":421,"HTTP_STATUS_MOVED_PERMANENTLY":301,"HTTP_STATUS_MULTIPLE_CHOICES":300,"HTTP_STATUS_MULTI_STATUS":207,"HTTP_STATUS_NETWORK_AUTHENTICATION_REQUIRED":511,"HTTP_STATUS_NON_AUTHORITATIVE_INFORMATION":203,"HTTP_STATUS_NOT_ACCEPTABLE":406,"HTTP_STATUS_NOT_EXTENDED":510,"HTTP_STATUS_NOT_FOUND":404,"HTTP_STATUS_NOT_IMPLEMENTED":501,"HTTP_STATUS_NOT_MODIFIED":304,"HTTP_STATUS_NO_CONTENT":204,"HTTP_STATUS_OK":200,"HTTP_STATUS_PARTIAL_CONTENT":206,"HTTP_STATUS_PAYLOAD_TOO_LARGE":413,"HTTP_STATUS_PAYMENT_REQUIRED":402,"HTTP_STATUS_PERMANENT_REDIRECT":308,"HTTP_STATUS_PRECONDITION_FAILED":412,"HTTP_STATUS_PRECONDITION_REQUIRED":428,"HTTP_STATUS_PROCESSING":102,"HTTP_STATUS_PROXY_AUTHENTICATION_REQUIRED":407,"HTTP_STATUS_RANGE_NOT_SATISFIABLE":416,"HTTP_STATUS_REQUEST_HEADER_FIELDS_TOO_LARGE":431,"HTTP_STATUS_REQUEST_TIMEOUT":408,"HTTP_STATUS_RESET_CONTENT":205,"HTTP_STATUS_SEE_OTHER":303,"HTTP_STATUS_SERVICE_UNAVAILABLE":503,"HTTP_STATUS_SWITCHING_PROTOCOLS":101,"HTTP_STATUS_TEAPOT":418,"HTTP_STATUS_TEMPORARY_REDIRECT":307,"HTTP_STATUS_TOO_EARLY":425,"HTTP_STATUS_TOO_MANY_REQUESTS":429,"HTTP_STATUS_UNAUTHORIZED":401,"HTTP_STATUS_UNAVAILABLE_FOR_LEGAL_REASONS":451,"HTTP_STATUS_UNPROCESSABLE_ENTITY":422,"HTTP_STATUS_UNSUPPORTED_MEDIA_TYPE":415,"HTTP_STATUS_UPGRADE_REQUIRED":426,"HTTP_STATUS_URI_TOO_LONG":414,"HTTP_STATUS_USE_PROXY":305,"HTTP_STATUS_VARIANT_ALSO_NEGOTIATES":506};

(function () {
  function escape(str) { return encodeURIComponent(str); }
  function unescape(s) {
    return String(s).replace(/(%[0-9a-fA-F]{2})+/g, function (m) { try { return decodeURIComponent(m); } catch (e) { return m; } });
  }
  function stringifyPrim(v) {
    if (typeof v === 'string') return v;
    if (typeof v === 'number' && isFinite(v)) return '' + v;
    if (typeof v === 'bigint') return '' + v;
    if (typeof v === 'boolean') return v ? 'true' : 'false';
    return '';
  }
  function stringify(obj, sep, eq, options) {
    sep = sep || '&'; eq = eq || '=';
    var enc = (options && typeof options.encodeURIComponent === 'function') ? options.encodeURIComponent : escape;
    if (obj === null || typeof obj !== 'object') return '';
    var parts = [];
    Object.keys(obj).forEach(function (k) {
      var v = obj[k], ks = enc(stringifyPrim(k)) + eq;
      if (Array.isArray(v)) {
        v.forEach(function (x) { parts.push(ks + enc(stringifyPrim(x))); });
      } else {
        parts.push(ks + enc(stringifyPrim(v)));
      }
    });
    return parts.join(sep);
  }
  function parse(qs, sep, eq, options) {
    sep = sep || '&'; eq = eq || '=';
    var maxKeys = (options && typeof options.maxKeys === 'number') ? options.maxKeys : 1000;
    var dec = (options && typeof options.decodeURIComponent === 'function') ? options.decodeURIComponent : unescape;
    var obj = Object.create(null);
    if (typeof qs !== 'string' || qs.length === 0) return obj;
    var pieces = qs.split(sep);
    if (maxKeys > 0 && pieces.length > maxKeys) pieces = pieces.slice(0, maxKeys);
    pieces.forEach(function (p) {
      if (p.length === 0) return;
      var i = p.indexOf(eq), k, v;
      if (i >= 0) { k = p.slice(0, i); v = p.slice(i + eq.length); } else { k = p; v = ''; }
      k = dec(k.replace(/\+/g, ' ')); v = dec(v.replace(/\+/g, ' '));
      if (k in obj) {
        if (Array.isArray(obj[k])) obj[k].push(v); else obj[k] = [obj[k], v];
      } else {
        obj[k] = v;
      }
    });
    return obj;
  }
  __builtinModules.querystring = {
    parse: parse, stringify: stringify, decode: parse, encode: stringify,
    escape: escape, unescape: unescape
  };
  var H2_CONSTANTS_HOLDER = 0;
  __builtinModules.http2 = {
    constants: H2_CONSTANTS,
    connect: function () { var e = new Error('http2.connect is not supported by nfcast-node (no HTTP/2 transport)'); e.code = 'ERR_NOT_SUPPORTED'; throw e; },
    createServer: function () { var e = new Error('http2.createServer is not supported by nfcast-node'); e.code = 'ERR_NOT_SUPPORTED'; throw e; },
    createSecureServer: function () { var e = new Error('http2.createSecureServer is not supported by nfcast-node'); e.code = 'ERR_NOT_SUPPORTED'; throw e; }
  };
})();

// ---- v8: getHeapStatistics only (the spike has no V8 heap to report; the limit is a fixed 4 GiB) ----
(function () {
  __builtinModules.v8 = {
    getHeapStatistics: function () {
      return {
        total_heap_size: 0, total_heap_size_executable: 0, total_physical_size: 0,
        total_available_size: 4294967296, used_heap_size: 0, heap_size_limit: 4294967296,
        malloced_memory: 0, peak_malloced_memory: 0, does_zap_garbage: 0,
        number_of_native_contexts: 1, number_of_detached_contexts: 0,
        total_global_handles_size: 0, used_global_handles_size: 0, external_memory: 0
      };
    },
    setFlagsFromString: function () {}
  };
})();
