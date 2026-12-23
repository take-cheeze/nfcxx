// Integer kernels over one flat memory, the style of C compiled to JavaScript (asm.js): every value is a 32-bit integer,
// the memory is one typed array, the functions are long and there is no object. ChaCha20 blocks and SHA-256.
var HEAP = new ArrayBuffer(1 << 16);
var HEAP8 = new Uint8Array(HEAP);
var HEAP32 = new Int32Array(HEAP);

function chacha_block(st, out, rounds) {
  st = st | 0; out = out | 0; rounds = rounds | 0;
  var x0 = HEAP32[st >> 2] | 0, x1 = HEAP32[(st + 4) >> 2] | 0, x2 = HEAP32[(st + 8) >> 2] | 0, x3 = HEAP32[(st + 12) >> 2] | 0;
  var x4 = HEAP32[(st + 16) >> 2] | 0, x5 = HEAP32[(st + 20) >> 2] | 0, x6 = HEAP32[(st + 24) >> 2] | 0, x7 = HEAP32[(st + 28) >> 2] | 0;
  var x8 = HEAP32[(st + 32) >> 2] | 0, x9 = HEAP32[(st + 36) >> 2] | 0, x10 = HEAP32[(st + 40) >> 2] | 0, x11 = HEAP32[(st + 44) >> 2] | 0;
  var x12 = HEAP32[(st + 48) >> 2] | 0, x13 = HEAP32[(st + 52) >> 2] | 0, x14 = HEAP32[(st + 56) >> 2] | 0, x15 = HEAP32[(st + 60) >> 2] | 0;
  var i = 0;
  for (i = 0; (i | 0) < (rounds | 0); i = (i + 2) | 0) {
    x0 = (x0 + x4) | 0; x12 ^= x0; x12 = (x12 << 16) | (x12 >>> 16); x8 = (x8 + x12) | 0; x4 ^= x8; x4 = (x4 << 12) | (x4 >>> 20);
    x0 = (x0 + x4) | 0; x12 ^= x0; x12 = (x12 << 8) | (x12 >>> 24); x8 = (x8 + x12) | 0; x4 ^= x8; x4 = (x4 << 7) | (x4 >>> 25);
    x1 = (x1 + x5) | 0; x13 ^= x1; x13 = (x13 << 16) | (x13 >>> 16); x9 = (x9 + x13) | 0; x5 ^= x9; x5 = (x5 << 12) | (x5 >>> 20);
    x1 = (x1 + x5) | 0; x13 ^= x1; x13 = (x13 << 8) | (x13 >>> 24); x9 = (x9 + x13) | 0; x5 ^= x9; x5 = (x5 << 7) | (x5 >>> 25);
    x2 = (x2 + x6) | 0; x14 ^= x2; x14 = (x14 << 16) | (x14 >>> 16); x10 = (x10 + x14) | 0; x6 ^= x10; x6 = (x6 << 12) | (x6 >>> 20);
    x2 = (x2 + x6) | 0; x14 ^= x2; x14 = (x14 << 8) | (x14 >>> 24); x10 = (x10 + x14) | 0; x6 ^= x10; x6 = (x6 << 7) | (x6 >>> 25);
    x3 = (x3 + x7) | 0; x15 ^= x3; x15 = (x15 << 16) | (x15 >>> 16); x11 = (x11 + x15) | 0; x7 ^= x11; x7 = (x7 << 12) | (x7 >>> 20);
    x3 = (x3 + x7) | 0; x15 ^= x3; x15 = (x15 << 8) | (x15 >>> 24); x11 = (x11 + x15) | 0; x7 ^= x11; x7 = (x7 << 7) | (x7 >>> 25);
    x0 = (x0 + x5) | 0; x15 ^= x0; x15 = (x15 << 16) | (x15 >>> 16); x10 = (x10 + x15) | 0; x5 ^= x10; x5 = (x5 << 12) | (x5 >>> 20);
    x0 = (x0 + x5) | 0; x15 ^= x0; x15 = (x15 << 8) | (x15 >>> 24); x10 = (x10 + x15) | 0; x5 ^= x10; x5 = (x5 << 7) | (x5 >>> 25);
    x1 = (x1 + x6) | 0; x12 ^= x1; x12 = (x12 << 16) | (x12 >>> 16); x11 = (x11 + x12) | 0; x6 ^= x11; x6 = (x6 << 12) | (x6 >>> 20);
    x1 = (x1 + x6) | 0; x12 ^= x1; x12 = (x12 << 8) | (x12 >>> 24); x11 = (x11 + x12) | 0; x6 ^= x11; x6 = (x6 << 7) | (x6 >>> 25);
    x2 = (x2 + x7) | 0; x13 ^= x2; x13 = (x13 << 16) | (x13 >>> 16); x8 = (x8 + x13) | 0; x7 ^= x8; x7 = (x7 << 12) | (x7 >>> 20);
    x2 = (x2 + x7) | 0; x13 ^= x2; x13 = (x13 << 8) | (x13 >>> 24); x8 = (x8 + x13) | 0; x7 ^= x8; x7 = (x7 << 7) | (x7 >>> 25);
    x3 = (x3 + x4) | 0; x14 ^= x3; x14 = (x14 << 16) | (x14 >>> 16); x9 = (x9 + x14) | 0; x4 ^= x9; x4 = (x4 << 12) | (x4 >>> 20);
    x3 = (x3 + x4) | 0; x14 ^= x3; x14 = (x14 << 8) | (x14 >>> 24); x9 = (x9 + x14) | 0; x4 ^= x9; x4 = (x4 << 7) | (x4 >>> 25);
  }
  HEAP32[out >> 2] = (x0 + (HEAP32[st >> 2] | 0)) | 0; HEAP32[(out + 4) >> 2] = (x1 + (HEAP32[(st + 4) >> 2] | 0)) | 0;
  HEAP32[(out + 8) >> 2] = (x2 + (HEAP32[(st + 8) >> 2] | 0)) | 0; HEAP32[(out + 12) >> 2] = (x3 + (HEAP32[(st + 12) >> 2] | 0)) | 0;
  HEAP32[(out + 16) >> 2] = (x4 + (HEAP32[(st + 16) >> 2] | 0)) | 0; HEAP32[(out + 20) >> 2] = (x5 + (HEAP32[(st + 20) >> 2] | 0)) | 0;
  HEAP32[(out + 24) >> 2] = (x6 + (HEAP32[(st + 24) >> 2] | 0)) | 0; HEAP32[(out + 28) >> 2] = (x7 + (HEAP32[(st + 28) >> 2] | 0)) | 0;
  HEAP32[(out + 32) >> 2] = (x8 + (HEAP32[(st + 32) >> 2] | 0)) | 0; HEAP32[(out + 36) >> 2] = (x9 + (HEAP32[(st + 36) >> 2] | 0)) | 0;
  HEAP32[(out + 40) >> 2] = (x10 + (HEAP32[(st + 40) >> 2] | 0)) | 0; HEAP32[(out + 44) >> 2] = (x11 + (HEAP32[(st + 44) >> 2] | 0)) | 0;
  HEAP32[(out + 48) >> 2] = (x12 + (HEAP32[(st + 48) >> 2] | 0)) | 0; HEAP32[(out + 52) >> 2] = (x13 + (HEAP32[(st + 52) >> 2] | 0)) | 0;
  HEAP32[(out + 56) >> 2] = (x14 + (HEAP32[(st + 56) >> 2] | 0)) | 0; HEAP32[(out + 60) >> 2] = (x15 + (HEAP32[(st + 60) >> 2] | 0)) | 0;
}

var K = [
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
  0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
  0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
  0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
  0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
  0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2];
var KP = 1024, WP = 2048, HP = 4096, MP = 8192;  // the round constants, the schedule, the state, the message block
for (var k = 0; k < 64; k++) HEAP32[(KP + k * 4) >> 2] = K[k];

function sha256_block(hp, mp) {
  hp = hp | 0; mp = mp | 0;
  var a = 0, b = 0, c = 0, d = 0, e = 0, f = 0, g = 0, h = 0, i = 0, t1 = 0, t2 = 0, w = 0, s0 = 0, s1 = 0;
  for (i = 0; (i | 0) < 16; i = (i + 1) | 0) {
    HEAP32[(WP + (i << 2)) >> 2] = (HEAP8[(mp + (i << 2)) | 0] << 24) | (HEAP8[(mp + (i << 2) + 1) | 0] << 16) |
                                   (HEAP8[(mp + (i << 2) + 2) | 0] << 8) | HEAP8[(mp + (i << 2) + 3) | 0];
  }
  for (i = 16; (i | 0) < 64; i = (i + 1) | 0) {
    w = HEAP32[(WP + ((i - 15) << 2)) >> 2] | 0; s0 = ((w >>> 7) | (w << 25)) ^ ((w >>> 18) | (w << 14)) ^ (w >>> 3);
    w = HEAP32[(WP + ((i - 2) << 2)) >> 2] | 0; s1 = ((w >>> 17) | (w << 15)) ^ ((w >>> 19) | (w << 13)) ^ (w >>> 10);
    HEAP32[(WP + (i << 2)) >> 2] = ((HEAP32[(WP + ((i - 16) << 2)) >> 2] | 0) + s0 + (HEAP32[(WP + ((i - 7) << 2)) >> 2] | 0) + s1) | 0;
  }
  a = HEAP32[hp >> 2] | 0; b = HEAP32[(hp + 4) >> 2] | 0; c = HEAP32[(hp + 8) >> 2] | 0; d = HEAP32[(hp + 12) >> 2] | 0;
  e = HEAP32[(hp + 16) >> 2] | 0; f = HEAP32[(hp + 20) >> 2] | 0; g = HEAP32[(hp + 24) >> 2] | 0; h = HEAP32[(hp + 28) >> 2] | 0;
  for (i = 0; (i | 0) < 64; i = (i + 1) | 0) {
    s1 = ((e >>> 6) | (e << 26)) ^ ((e >>> 11) | (e << 21)) ^ ((e >>> 25) | (e << 7));
    t1 = (h + s1 + ((e & f) ^ (~e & g)) + (HEAP32[(KP + (i << 2)) >> 2] | 0) + (HEAP32[(WP + (i << 2)) >> 2] | 0)) | 0;
    s0 = ((a >>> 2) | (a << 30)) ^ ((a >>> 13) | (a << 19)) ^ ((a >>> 22) | (a << 10));
    t2 = (s0 + ((a & b) ^ (a & c) ^ (b & c))) | 0;
    h = g; g = f; f = e; e = (d + t1) | 0; d = c; c = b; b = a; a = (t1 + t2) | 0;
  }
  HEAP32[hp >> 2] = ((HEAP32[hp >> 2] | 0) + a) | 0; HEAP32[(hp + 4) >> 2] = ((HEAP32[(hp + 4) >> 2] | 0) + b) | 0;
  HEAP32[(hp + 8) >> 2] = ((HEAP32[(hp + 8) >> 2] | 0) + c) | 0; HEAP32[(hp + 12) >> 2] = ((HEAP32[(hp + 12) >> 2] | 0) + d) | 0;
  HEAP32[(hp + 16) >> 2] = ((HEAP32[(hp + 16) >> 2] | 0) + e) | 0; HEAP32[(hp + 20) >> 2] = ((HEAP32[(hp + 20) >> 2] | 0) + f) | 0;
  HEAP32[(hp + 24) >> 2] = ((HEAP32[(hp + 24) >> 2] | 0) + g) | 0; HEAP32[(hp + 28) >> 2] = ((HEAP32[(hp + 28) >> 2] | 0) + h) | 0;
}

function hex(p, n) {
  var s = "";
  for (var i = 0; i < n; i++) s += (HEAP32[(p + i * 4) >> 2] >>> 0).toString(16).padStart(8, "0");
  return s;
}

var N = typeof BENCH_N === "number" ? BENCH_N : 1;
// ChaCha20: a keystream, each block hashed into the next block's key.
var ST = 16384, OUT = 16640;
var sigma = [0x61707865, 0x3320646e, 0x79622d32, 0x6b206574];
for (var j = 0; j < 16; j++) HEAP32[(ST + j * 4) >> 2] = j < 4 ? sigma[j] : Math.imul(j, 0x9e3779b9);
for (var n = 0; n < 6000 * N; n++) {
  chacha_block(ST, OUT, 20);
  HEAP32[(ST + 48) >> 2] = (HEAP32[(ST + 48) >> 2] + 1) | 0;
  HEAP32[(ST + 16 + (n & 7) * 4) >> 2] ^= HEAP32[(OUT + (n & 15) * 4) >> 2];
}
console.log("chacha20", hex(OUT, 16));
// SHA-256: a chain of compressions over a block that the state feeds back into.
var iv = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19];
for (j = 0; j < 8; j++) HEAP32[(HP + j * 4) >> 2] = iv[j];
for (j = 0; j < 64; j++) HEAP8[MP + j] = (j * 37 + 11) & 255;
for (n = 0; n < 5000 * N; n++) {
  sha256_block(HP, MP);
  HEAP8[MP + (n & 63)] ^= HEAP8[HP + (n & 31)];
}
console.log("sha256", hex(HP, 8));
