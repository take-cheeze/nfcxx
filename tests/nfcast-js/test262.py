#!/usr/bin/env python3
"""Scores nfcast-js on test262 (https://github.com/tc39/test262), the way ComplyECMA does: every test file runs in sloppy
and in strict mode (unless its flags say otherwise) and passes only when every run passes.

  tests/nfcast-js/test262.py DRIVER TEST262_DIR [--out results.json] [--filter SUBSTRING] [--jobs N] [--timeout SECONDS]

DRIVER is the built tests/nfcast-js/driver (NFCAST_JS_KEEP=dir tests/nfcast-js/run.sh leaves one in dir). The summary lists
the share passing per directory; --out writes each file's verdict. A test that needs a host hook the driver has not
($262.createRealm, $262.agent) is listed apart, as not measurable. Not part of run.sh: test262 is not vendored.
"""
import argparse, collections, json, os, re, resource, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

META = re.compile(r'/\*---(.*?)---\*/', re.S)


def meta_of(src):
    m = META.search(src)
    text = m.group(1) if m else ''
    def items(key):
        k = re.search(r'^\s*' + key + r':\s*(.*?)(?=^\s*\w[\w-]*:|\Z)', text, re.S | re.M)
        if not k:
            return []
        body = k.group(1)
        inline = re.match(r'\s*\[(.*?)\]', body, re.S)
        if inline:
            return [x.strip() for x in inline.group(1).split(',') if x.strip()]
        return [x.strip() for x in re.findall(r'^\s*-\s*(.+)$', body, re.M)]
    neg = re.search(r'^\s*negative:\s*\n((?:\s+.*\n?)+)', text, re.M)
    negative = None
    if neg:
        t = re.search(r'type:\s*(\w+)', neg.group(1))
        negative = t.group(1) if t else 'Error'
    return {'includes': items('includes'), 'flags': items('flags'), 'features': items('features'), 'negative': negative}


def limit_memory():
    resource.setrlimit(resource.RLIMIT_AS, (2 << 30, 2 << 30))  # a test that allocates without end fails, not the machine


def run_one(args):
    driver, root, path, timeout, tmpdir = args
    with open(path, encoding='utf-8', errors='replace') as f:
        src = f.read()
    meta = meta_of(src)
    flags = meta['flags']
    rel = os.path.relpath(path, os.path.join(root, 'test'))
    if re.search(r'\$262\.(createRealm|agent|IsHTMLDDA|AbstractModuleSource)', src) or 'CanBlockIsFalse' in flags or 'CanBlockIsTrue' in flags:
        return rel, 'unmeasurable', '$262'  # the driver's $262 has no other realms or agents
    module = 'module' in flags
    harness = []
    if 'raw' not in flags:
        names = ['assert.js', 'sta.js'] + (['doneprintHandle.js'] if 'async' in flags else []) + meta['includes']
        for n in names:
            with open(os.path.join(root, 'harness', n), encoding='utf-8') as f:
                harness.append(f.read())
    modes = [False] if 'noStrict' in flags or 'raw' in flags or module else [True] if 'onlyStrict' in flags else [False, True]
    for strict in modes:
        # A module test: the harness as a script, then the file itself as a module (its imports are relative to it).
        text = ('"use strict";\n' if strict else '') + '\n'.join(harness) + '\n' + ('' if module else src)
        fd, name = tempfile.mkstemp(suffix='.js', dir=tmpdir)
        with os.fdopen(fd, 'w', encoding='utf-8', errors='surrogatepass') as f:
            f.write(text)
        try:
            p = subprocess.run([driver, name] + (['--module', path] if module else ['--as', path]), capture_output=True, timeout=timeout, preexec_fn=limit_memory)
        except subprocess.TimeoutExpired:
            return rel, 'fail', 'timeout'
        finally:
            os.unlink(name)
        err = p.stderr.decode('utf-8', 'replace')
        if p.returncode < 0 or p.returncode > 1:
            return rel, 'fail', 'crash %d' % p.returncode
        first = err.split('\n', 1)[0][:160]
        if meta['negative']:
            if p.returncode == 0 or ('Uncaught ' + meta['negative']) not in err:
                return rel, 'fail', 'expected ' + meta['negative'] + ', got: ' + (first or 'no error')
        elif p.returncode != 0:
            return rel, 'fail', first
        elif 'async' in flags and b'Test262:AsyncTestComplete' not in p.stdout:
            return rel, 'fail', 'async test did not complete'
    return rel, 'pass', ''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('driver')
    ap.add_argument('test262')
    ap.add_argument('--out')
    ap.add_argument('--filter', default='')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--timeout', type=float, default=10)
    a = ap.parse_args()
    files = []
    for d, _, names in os.walk(os.path.join(a.test262, 'test')):
        for n in names:
            if n.endswith('.js') and '_FIXTURE' not in n and a.filter in os.path.join(d, n):
                files.append(os.path.join(d, n))
    files.sort()
    results = {}
    with tempfile.TemporaryDirectory() as tmp, ThreadPoolExecutor(a.jobs) as pool:
        work = [(os.path.abspath(a.driver), a.test262, f, a.timeout, tmp) for f in files]
        for i, (rel, verdict, why) in enumerate(pool.map(run_one, work)):
            results[rel] = [verdict, why]
            if i % 5000 == 4999:
                print('  %d / %d' % (i + 1, len(files)), file=sys.stderr, flush=True)
    if a.out:
        with open(a.out, 'w') as f:
            json.dump(results, f, indent=0, sort_keys=True)
    by = collections.defaultdict(lambda: collections.Counter())
    for rel, (verdict, _) in results.items():
        parts = rel.split(os.sep)
        for key in ('total', parts[0], '/'.join(parts[:2])):
            by[key][verdict] += 1
    for key in sorted(by, key=lambda k: (k.count('/'), k)):
        c = by[key]
        n = c['pass'] + c['fail']
        if key.count('/') and n + c['unmeasurable'] < 150:
            continue
        print('%-40s %6.1f%%  %6d of %6d  (%d not measurable)' % (key, 100.0 * c['pass'] / n if n else 0, c['pass'], n, c['unmeasurable']))


if __name__ == '__main__':
    main()
