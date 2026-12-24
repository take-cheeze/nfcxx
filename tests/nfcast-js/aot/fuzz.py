#!/usr/bin/env python3
"""Writes a JavaScript program of random functions over numbers, for comparing lowered code with the evaluator (run.sh,
NFCAST_JS_AOT=1) and, by hand, with Node.js:  fuzz.py SEED [FUNCTIONS] > program.js
Each function has loops, counters, branches, typed arrays and plain ones, a captured variable, calls and a try, and is called
with integers at the edges of int32, fractions, -0, NaN, strings, booleans, null and undefined."""
import random
import sys

rnd = random.Random(int(sys.argv[1]))
count = int(sys.argv[2]) if len(sys.argv) > 2 else 40
CONSTS = ["0", "1", "2", "3", "7", "8", "13", "31", "32", "255", "256", "65535", "2147483647", "2147483648", "4294967295", "0.5", "1.5",
          "9007199254740991", "-1", "-2", "-7", "-2147483648", "1e10", "-0", "0x5bd1e995"]
LOCALS = ["a", "b", "x", "y", "z", "i", "cell"]


def expr(d):
    r = rnd.random()
    if d <= 0 or r < 0.12:
        return rnd.choice(LOCALS) if rnd.random() < 0.7 else "(" + rnd.choice(CONSTS) + ")"
    if r < 0.5:
        return f"({expr(d - 1)} {rnd.choice(['&', '|', '^', '<<', '>>', '>>>', '|', '&'])} {expr(d - 1)})"
    if r < 0.76:
        return f"({expr(d - 1)} {rnd.choice(['+', '-', '*', '*', '%', '/', '+', '-'])} {expr(d - 1)})"
    if r < 0.82:
        return f"({rnd.choice(['~', '-', '+', '- -'])}{expr(d - 1)})"
    if r < 0.86:
        return f"{rnd.choice(['I32', 'U32', 'U8', 'F64', 'ARR'])}[{expr(d - 1)} & 7]"
    if r < 0.88:
        return f"(ARR[{expr(d - 1)}] | 0)"
    if r < 0.91:
        return f"({cond(d - 1)} ? {expr(d - 1)} : {expr(d - 1)})"
    if r < 0.93:
        return f"({expr(d - 1)} {rnd.choice(['&&', '||', '??'])} {expr(d - 1)})"
    if r < 0.95:
        return rnd.choice(["Math.imul", "Math.max", "id2"]) + f"({expr(d - 1)}, {expr(d - 1)})"
    if r < 0.97:
        return f"({rnd.choice(['x', 'y', 'z', 'cell'])}{rnd.choice(['++', '--'])})"
    return f"({cond(d - 1)})"


def cond(d):
    return f"{expr(d)} {rnd.choice(['<', '<=', '>', '>=', '==', '!=', '===', '!=='])} {expr(d)}"


def stmt(d, loops):
    r = rnd.random()
    if r > 0.97:  # integers whose product, negation or remainder may be -0
        return f"z = {rnd.choice([f'({expr(1)} | 0) * ({expr(1)} & 3)', f'({expr(1)} & 1) * ({expr(1)} >> 28)', f'-({expr(1)} & 1)', f'({expr(1)} | 0) % 4'])};"
    if r < 0.45 or d <= 0:
        return f"{rnd.choice(['x', 'y', 'z', 'cell'])} {rnd.choice(['=', '=', '+=', '-=', '^=', '|=', '>>>=', '*='])} {expr(3)};"
    if r < 0.6:
        return f"{rnd.choice(['I32', 'U32', 'U8', 'F64', 'ARR'])}[{expr(1)} & 7] = {expr(2)};"
    if r < 0.7:
        return f"if ({cond(2)}) {{ {block(d - 1, loops)} }} else {{ {block(d - 1, loops)} }}"
    if r < 0.78 and loops < 2:
        v = f"k{loops}"
        return f"for (let {v} = {rnd.choice(['0', '5', 'x | 0'])}, n{loops} = 0; n{loops} < {rnd.randint(2, 6)}; n{loops}++, {v} += {rnd.choice(['1', '3', '1000000007'])}) {{ {block(d - 1, loops + 1)} y ^= {v}; }}"
    if r < 0.84:
        return f"try {{ {block(d - 1, loops)} if ({cond(1)}) throw {expr(1)}; }} catch (e) {{ z = e; }}"
    if r < 0.92:
        return f"{rnd.choice(['x', 'y', 'z'])}{rnd.choice(['++', '--'])};"
    return f"o.p = {expr(2)}; x = o.p; o.q += {expr(1)};"


def block(d, loops):
    return " ".join(stmt(d, loops) for _ in range(rnd.randint(1, 3)))


print("""const I32 = new Int32Array(8), U32 = new Uint32Array(8), U8 = new Uint8Array(8), F64 = new Float64Array(8), ARR = [1, -2, 3.5, 4294967295, "6", undefined, -0, NaN];
const id2 = (p, q) => q, show = v => Object.is(v, -0) ? "-0" : String(v);
const args = [[0, 0], [1, -1], [2147483647, 1], [-2147483648, -1], [4294967295, 31], [0.5, -0], [NaN, Infinity], ["12", true], [null, undefined], [1e16, 3], [-5, 7]];
const fns = [];""")
for f in range(count):
    print(f"fns.push(function f{f}(a, b) {{ let x = {rnd.choice(['0', 'a | 0', 'a', 'a >>> 0'])}, y = {rnd.choice(['1', 'b | 0', 'b', '0.5'])}, z = 0, i = 0, cell = 3; const o = {{ p: 1, q: 2 }}, peek = () => cell; "
          f"for (i = 0; i < {rnd.randint(1, 6)}; i++) {{ {block(3, 0)} }} if (o.p != 1) z = (x | 0) * (y & 1); return [x, y, z, i, peek(), o.p, o.q].map(show).join(); }});")
print("""for (const f of fns) for (const [a, b] of args) { let r; try { r = f(a, b); } catch (e) { r = e.name; } console.log(f.name, r); }
console.log(I32.join(), U32.join(), U8.join(), F64.join(), ARR.map(show).join());""")
