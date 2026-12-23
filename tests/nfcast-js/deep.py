#!/usr/bin/env python3
"""Programs that are long or deep enough to exhaust a small C stack, run by DRIVER on a 256 KiB one (State::max_c_stack's
default is made for it): the parser, the compiler and JavaScript called from C must answer or refuse, never crash.

  tests/nfcast-js/deep.py DRIVER

- an operator chain of any length is compiled in a loop: it must give its value;
- nesting, and recursion through valueOf or a nested array's join, may be refused with a SyntaxError ("Too much
  nesting") or a RangeError past some depth, must work below a modest one, and must not end the process by a signal.
"""
import os, resource, subprocess, sys, tempfile

driver = os.path.abspath(sys.argv[1])
CATCH = "try { %s } catch (e) { console.log(e.constructor.name); }"
# name, program, the output when it runs through, whether it has to run through
cases = []
for n in (300, 100000):
    cases.append(("a sum of %d terms" % n, "var x=1;console.log(" + "+".join(["x"] * n) + ");", str(n), True))
    cases.append(("an && of %d terms" % n, "var x=1;console.log(" + "&&".join(["x"] * n) + ");", "1", True))
    cases.append(("an || of %d terms" % n, "var x=0;console.log(" + "||".join(["x"] * n) + "||7);", "7", True))
    cases.append(("a ?? of %d terms" % n, "var x=null;console.log(" + "??".join(["x"] * n) + "??7);", "7", True))
    cases.append(("a concatenation of %d strings" % n, "console.log((" + "+".join(['"a"'] * n) + ").length);", str(n), True))
    cases.append(("a mixed chain of %d operators" % n, "var x=3;console.log(" + "".join("x%s" % "+-*|^"[i % 5] for i in range(n)) + "1);", None, True))
    cases.append(("an eval of a sum of %d terms" % n, CATCH % ('console.log(eval("1"+"+1".repeat(%d)))' % n), str(n + 1), True))
for n in (60, 5000):
    must = n == 60
    cases.append(("%d nested blocks" % n, "var x=0;" + "{" * n + "x++;" + "}" * n + "console.log(x);", "1", must))
    cases.append(("%d nested ifs" % n, "var x=0;" + "if(x==0){" * n + "x++;" + "}" * n + "console.log(x);", "1", must))
    cases.append(("%d nested parentheses" % n, "console.log(" + "(" * n + "1" + ")" * n + ");", "1", must))
    cases.append(("%d nested functions" % n, "console.log(" + "(function(){return " * n + "1" + "})()" * n + ");", "1", must))
    cases.append(("%d nested arrays" % n, "console.log(JSON.stringify(" + "[" * n + "]" * n + ").length);", str(2 * n), must))
    cases.append(("%d nested calls" % n, "function f(x){return x}console.log(" + "f(" * n + "1" + ")" * n + ");", "1", must))
    cases.append(("an else-if chain of %d" % n, "var x=%d,r=0;" % (n - 1) + "".join("%sif(x==%d){r=%d}" % ("else " if i else "", i, i) for i in range(n)) + "console.log(r);", str(n - 1), must))
    cases.append(("a conditional chain of %d" % n, "var x=%d;console.log(" % (n - 1) + "".join("x==%d?%d:" % (i, i) for i in range(n)) + "-1);", str(n - 1), must))
    cases.append(("a member chain of %d" % n, "var o={};o.a=o;console.log(typeof o" + ".a" * n + ");", "object", must))
    cases.append(("an assignment chain of %d" % n, "var " + ",".join("v%d" % i for i in range(n)) + ";" + "=".join("v%d" % i for i in range(n)) + "=7;console.log(v0);", "7", must))
    cases.append(("a new Function of %d parentheses" % n, CATCH % ('console.log(new Function("return " + "(".repeat(%d) + "1" + ")".repeat(%d))())' % (n, n)), "1", must))
    cases.append(("valueOf recursing %d deep" % n, CATCH % ("function f(d){ return d ? {valueOf(){return f(d-1)+1}}+0 : 0 } console.log(f(%d))" % n), str(n), must))
    cases.append(("the join of arrays nested %d deep" % n, CATCH % ("var o=[]; for (var i=0;i<%d;i++) o=[o]; console.log(String(o).length)" % n), "0", must))
    cases.append(("JSON of arrays nested %d deep" % n, CATCH % ('console.log(JSON.stringify(JSON.parse("[".repeat(%d)+"]".repeat(%d))).length)' % (n, n)), str(2 * n), must))

def small_stack():
    resource.setrlimit(resource.RLIMIT_STACK, (256 * 1024, 256 * 1024))

fail = 0
with tempfile.TemporaryDirectory() as tmp:
    path = os.path.join(tmp, "deep.js")
    for name, src, want, must in cases:
        with open(path, "w") as f:
            f.write(src)
        r = subprocess.run([driver, path], stdout=subprocess.PIPE, stderr=subprocess.PIPE, preexec_fn=small_stack)
        out, err = r.stdout.decode().strip(), r.stderr.decode().strip()
        refused = out in ("RangeError", "SyntaxError") or (r.returncode == 1 and ("Too much nesting" in err or "RangeError" in err))
        if r.returncode < 0:
            problem = "ended by signal %d" % -r.returncode
        elif refused:
            problem = "was refused (%s)" % (out or err.splitlines()[0]) if must else None
        elif r.returncode != 0 or (want is not None and out != want) or (want is None and not out):
            problem = "gave %r (exit %d): %s" % (out, r.returncode, err[:120])
        else:
            problem = None
        if problem:
            print("FAIL nfcast-js deep: %s %s" % (name, problem))
            fail = 1
if not fail:
    print("ok   nfcast-js deep: %d long or deep programs on a 256 KiB C stack answer or are refused" % len(cases))
sys.exit(fail)
