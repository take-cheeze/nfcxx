// Hand-written numeric code: classes, typed arrays as fields, small loops doing table lookups. Arithmetic in GF(256)
// by log / exp tables, matrices over it (products, Gaussian elimination), the shape of multivariate signature code.
class GF256 {
  constructor() {
    this.exp = new Uint8Array(512);
    this.log = new Uint8Array(256);
    let x = 1;
    for (let i = 0; i < 255; i++) {
      this.exp[i] = x;
      this.log[x] = i;
      x <<= 1;
      if (x & 0x100) x ^= 0x11d;
    }
    for (let i = 255; i < 512; i++) this.exp[i] = this.exp[i - 255];
  }
  mul(a, b) { return a === 0 || b === 0 ? 0 : this.exp[this.log[a] + this.log[b]]; }
  inv(a) { return this.exp[255 - this.log[a]]; }
}

class Matrix {
  constructor(field, rows, cols) {
    this.f = field;
    this.rows = rows;
    this.cols = cols;
    this.d = new Uint8Array(rows * cols);
  }
  get(r, c) { return this.d[r * this.cols + c]; }
  set(r, c, v) { this.d[r * this.cols + c] = v; }
  static random(field, rows, cols, rng) {
    const m = new Matrix(field, rows, cols);
    for (let i = 0; i < m.d.length; i++) m.d[i] = rng.next() & 255;
    return m;
  }
  mul(o) {
    const r = new Matrix(this.f, this.rows, o.cols), f = this.f;
    for (let i = 0; i < this.rows; i++) {
      for (let k = 0; k < this.cols; k++) {
        const a = this.d[i * this.cols + k];
        if (a === 0) continue;
        for (let j = 0; j < o.cols; j++) r.d[i * o.cols + j] ^= f.mul(a, o.d[k * o.cols + j]);
      }
    }
    return r;
  }
  // Solves this * x = b in place by Gaussian elimination; null when the matrix is singular.
  solve(b) {
    const n = this.rows, f = this.f, a = new Matrix(f, n, n + 1);
    for (let i = 0; i < n; i++) {
      for (let j = 0; j < n; j++) a.set(i, j, this.get(i, j));
      a.set(i, n, b[i]);
    }
    for (let c = 0; c < n; c++) {
      let p = c;
      while (p < n && a.get(p, c) === 0) p++;
      if (p === n) return null;
      if (p !== c) for (let j = c; j <= n; j++) { const t = a.get(c, j); a.set(c, j, a.get(p, j)); a.set(p, j, t); }
      const iv = f.inv(a.get(c, c));
      for (let j = c; j <= n; j++) a.set(c, j, f.mul(a.get(c, j), iv));
      for (let i = 0; i < n; i++) {
        if (i === c) continue;
        const m = a.get(i, c);
        if (m === 0) continue;
        for (let j = c; j <= n; j++) a.set(i, j, a.get(i, j) ^ f.mul(m, a.get(c, j)));
      }
    }
    const x = new Uint8Array(n);
    for (let i = 0; i < n; i++) x[i] = a.get(i, n);
    return x;
  }
}

class Rng {  // xorshift32
  constructor(seed) { this.s = seed | 0; }
  next() {
    let s = this.s;
    s ^= s << 13; s ^= s >>> 17; s ^= s << 5;
    return (this.s = s | 0) >>> 0;
  }
}

const N = typeof BENCH_N === "number" ? BENCH_N : 1;
const gf = new GF256(), rng = new Rng(20261223);
let sum = 0, solved = 0;
for (let round = 0; round < 6 * N; round++) {
  const a = Matrix.random(gf, 24, 24, rng), b = Matrix.random(gf, 24, 24, rng);
  const p = a.mul(b);
  const rhs = new Uint8Array(24);
  for (let i = 0; i < 24; i++) rhs[i] = rng.next() & 255;
  const x = p.solve(rhs);
  if (x) {
    solved++;
    // check: p * x == rhs
    for (let i = 0; i < 24; i++) {
      let acc = 0;
      for (let j = 0; j < 24; j++) acc ^= gf.mul(p.get(i, j), x[j]);
      if (acc !== rhs[i]) throw new Error("wrong solution");
      sum = (sum * 31 + x[i]) >>> 0;
    }
  }
  for (let i = 0; i < p.d.length; i++) sum = (sum + p.d[i] * (i + 1)) >>> 0;
}
console.log("gf256", solved, sum.toString(16));
