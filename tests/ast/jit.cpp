// Checks of the machine-code tier for loops (docs/notes/ast.md, "JIT") through the C++ API: for each loop of the test programs the
// JIT's result is the interpreter's, the counters say what the JIT did (compiled, entered, refused, a guard that failed), and a set of
// generated integer loops (with wraparound, nested loops, breaks, and conditions) agree with the interpreter. Last, the sampling
// profiler of the compiled loops (profile_section), and their counters (count_section). The JIT runs on any host
// as far as these checks go; on a host that is not x86-64 Linux it refuses every loop, and the checks say so and pass.
// Exit status 0 when every check passes.
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "nfcast.hpp"
#include "nfcast_jit.hpp"
#include "nfcast_jitprof.hpp"

using nfcast::Rets;
using nfcast::State;
using nfcast::Thrown;
using nfcast::TierOptions;
using nfcast::Value;

static int failures = 0, checks = 0;
#define CHECK(c)                                                       \
  do {                                                                 \
    ++checks;                                                          \
    if (!(c)) {                                                        \
      std::printf("FAIL line %d: %s\n", __LINE__, #c);                 \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

// The printed results with the sign of a nan dropped. The sign of a nan made from two nan operands is not the language's: C and IEEE 754
// leave the propagation of a nan's sign to the implementation, and the interpreter's own result depends on the operand order its C
// compiler chooses, which differs between the back ends (the JIT takes the left operand's nan, as SSE does). The mixed batch compares
// with it dropped; every other value, and every explicit case, is compared exactly.
static std::string without_nan_sign(std::string s) {
  for (std::size_t p = s.find("-nan"); p != std::string::npos; p = s.find("-nan", p)) s.erase(p, 1);
  return s;
}

// Runs CODE as a chunk and returns its results as text ("1,2.5,true"), or "ERR:" and the message.
static std::string eval(State& S, const std::string& code) {
  std::string err;
  nfcast::Closure* cl = S.load(code, "test", &err);
  if (!cl) return "SYNTAX:" + err;
  Rets out;
  try {
    S.call(Value::function(cl), nullptr, 0, out);
  } catch (Thrown& t) {
    return "ERR:" + S.tostring(t.v);
  }
  std::string r;
  for (int i = 0; i < out.n; ++i) {
    if (i) r += ",";
    r += S.tostring(out.p[i]);
  }
  return r;
}

// The JIT on, every loop taken over at its first edge (after one iteration in the interpreter); the C tier's loops are off, and
// the function-level threshold is out of reach (the programs here have no functions).
static void jit_on(State& S) {
  TierOptions o;
  o.mode = TierOptions::Sync;
  o.jit = true;
  o.osr = false;
  o.threshold = 1000000;
  o.loop_threshold = 1;
  S.enable_tier(o);
}

// What the counters must say about a program's loops (ENTERED: compiled, and taken over at least twice; DEOPT: compiled, and the
// code stopped at a zero divisor once, which the error of the program shows).
// MIXED: compiled, and a takeover refused by the guard after one that ran (a float local compiled as a float, entered with an integer).
enum Expect { ANY, COMPILED, ENTERED, REFUSED, GUARD, DEOPT, MIXED, VERSIONS };

struct Case {
  const char* name;
  const char* code;
  Expect want;
};

static const Case cases[] = {
    {"while with comparisons",
     "local s, i = 0, 0\n"
     "while i < 1000 do\n"
     "  if i < 500 then s = s + i * 3 elseif i < 800 then s = s - i else s = s + 1 end\n"
     "  i = i + 1\n"
     "end\n"
     "return s, i",
     COMPILED},
    {"nested numeric for loops with a negative step and a break",
     "local acc = 0\n"
     "for i = 1, 60 do\n"
     "  for j = 10, 1, -3 do\n"
     "    if j == 4 then break end\n"
     "    acc = acc + i * j\n"
     "  end\n"
     "  for k = i, 100, 7 do acc = acc - k end\n"
     "  if acc > 100000 then break end\n"
     "end\n"
     "return acc",
     COMPILED},
    {"repeat with wraparound and a break",
     "local x, n = 1, 0\n"
     "repeat\n"
     "  x = x * 6364136223846793005 + 1442695040888963407\n"
     "  n = n + 1\n"
     "  if n >= 300 then break end\n"
     "until x < 0\n"
     "return x, n",
     COMPILED},
    {"overflow wraps as the interpreter's integers do",
     "local m = 9223372036854775807\n"
     "local r = 0\n"
     "for i = 1, 5 do m = m + 1 r = r + 1 end\n"
     "local p = 3037000500\n"
     "for i = 1, 4 do p = p * p end\n"
     "local q = -9223372036854775807\n"
     "for i = 1, 3 do q = q - 2 end\n"
     "return m, r, p, q",
     COMPILED},
    {"a float added to an integer local after the takeover: refused (the local would change type)",
     "local f = 2.5\n"
     "local s, i = 0, 0\n"
     "while i < 10 do if i == 5 then s = s + f end i = i + 1 end\n"
     "return s",
     REFUSED},
    {"a float local compiled as a float, entered later with an integer: a second version of the code runs those entries",
     "local x = 2.5\n"
     "local s = 0.0\n"
     "for k = 1, 4 do\n"
     "  local y = (k == 1) and x or 3\n"
     "  local i = 0\n"
     "  while i < 3 do s = s + y i = i + 1 end\n"
     "end\n"
     "return s",
     VERSIONS},
    {"a float local compiled as a float, entered later with a string (which the arithmetic converts): the guard fails on those entries",
     "local x = 2.5\n"
     "local s = 0.0\n"
     "for k = 1, 4 do\n"
     "  local y = (k == 1) and x or '3'\n"
     "  local i = 0\n"
     "  while i < 3 do s = s + y i = i + 1 end\n"
     "end\n"
     "return s",
     MIXED},
    {"an integer local that takes a float quotient after the takeover: refused (the local would change type)",
     "local q = 0\n"
     "for i = 1, 20 do if i == 5 then q = q + i / 3 end end\n"
     "return q",
     REFUSED},
    {"a float local assigned an integer after the takeover: refused",
     "local x = 0.5\n"
     "for i = 1, 5 do if i == 3 then x = i end end\n"
     "return x",
     REFUSED},
    {"a float local and an integer local in sibling blocks, with the frame slot reused: each keeps its type",
     "local acc, n = 0.0, 0\n"
     "for i = 1, 30 do\n"
     "  do local t = i / 4 acc = acc + t end\n"
     "  do local k = i * 3 n = n + k end\n"
     "  do local t2 = 2.5 * i acc = acc - t2 + 1 end\n"
     "  do local u = i // 2 n = n - u end\n"
     "end\n"
     "return acc, n",
     COMPILED},
    {"float division with a float accumulator, and a zero divisor that is not an error",
     "local q, z = 0.0, 0.0\n"
     "for i = 1, 20 do q = q + i / 3 + 1 / (z + i - 1) end\n"
     "return q",
     COMPILED},
    {"a power with a float accumulator",
     "local q = 0.0\n"
     "for i = 1, 20 do q = q + i ^ 2 + 2 ^ (i / 4) end\n"
     "return q",
     COMPILED},
    {"floor division and modulo on positive and negative operands, constant and compound, as the interpreter's",
     "local q, r = 0, 0\n"
     "for a = -20, 20 do\n"
     "  for b = -5, 5 do\n"
     "    if b ~= 0 then\n"
     "      q = q * 31 + a // b + (a * 3 - 1) // (b * 2 - 1)\n"
     "      r = r * 37 + a % b + (a * 5 + 2) % (b + 7) + a % 4 - a // 3\n"
     "    end\n"
     "  end\n"
     "end\n"
     "return q, r",
     COMPILED},
    {"floor division by -1 and modulo by -1 at the smallest integer: the wraparound, no error",
     "local m = -9223372036854775807 - 1\n"
     "local q, r, n = 0, 0, 0\n"
     "for i = 1, 4 do\n"
     "  q = q + m // -1\n"
     "  r = r + m % -1 + (m + i) % -1\n"
     "  n = n + (m + i) // -1\n"
     "end\n"
     "return m // -1, m % -1, q, r, n",
     COMPILED},
    {"a zero divisor on the seventh iteration: the interpreter's error, at the same line, with the loop's state",
     "local s = 0\n"
     "for i = 1, 9 do\n"
     "  s = s + 100 // (7 - i)\n"
     "end\n"
     "return s",
     DEOPT},
    {"a floor division by zero in a while condition, after the divisions that are fine",
     "local z, n = 4, 0\n"
     "while 100 // z > 0 do\n"
     "  z = z - 1\n"
     "  n = n + 1\n"
     "end\n"
     "return n",
     DEOPT},
    {"a zero divisor in a compound operand, with a value pushed for the left one",
     "local s = 0\n"
     "for i = 1, 9 do\n"
     "  s = s + ((i * 2) + ((i * 3) // (5 - i)))\n"
     "end\n"
     "return s",
     DEOPT},
    {"a floor division by zero in the limit of an inner for loop",
     "local s = 0\n"
     "for i = 1, 5 do\n"
     "  for j = 1, 10 // (3 - i) do s = s + j end\n"
     "end\n"
     "return s",
     DEOPT},
    {"a modulo by zero in a repeat's condition, the divisor a live local that the loop counts",
     "local n = 0\n"
     "repeat n = n + 1 until 7 % (3 - n) < 0\n"
     "return n",
     DEOPT},
    {"a float for loop runs compiled",
     "local s = 0\n"
     "for x = 0.5, 3 do s = s + 1 end\n"
     "return s",
     COMPILED},
    {"a for loop with a float limit runs as an integer loop",
     "local s = 0\n"
     "for i = 1, 10.5 do s = s + i end\n"
     "return s",
     COMPILED},
    {"a multiple assignment and a while true with a break",
     "local a, b = 1, 2\n"
     "local n = 0\n"
     "while true do\n"
     "  a, b = b, a\n"
     "  n = n + 1\n"
     "  if n == 11 then break end\n"
     "end\n"
     "return a, b, n",
     COMPILED},
    {"locals declared in the loop, and a while inside it",
     "local total = 0\n"
     "for i = 1, 50 do\n"
     "  local j = 0\n"
     "  local k = i\n"
     "  while k > 0 do j = j + k k = k - 3 end\n"
     "  total = total + j\n"
     "end\n"
     "return total",
     COMPILED},
    {"a while re-entered many times, inside a loop that is refused",
     "local t = {}\n"
     "local total = 0\n"
     "for k = 1, 6 do\n"
     "  t.x = k\n"
     "  local x = 0\n"
     "  while x < k * 10 do x = x + 3 total = total + 1 end\n"
     "end\n"
     "return total",
     ENTERED},
    {"conditions: and, or, not, == and ~=",
     "local c, d = 0, 0\n"
     "for i = 1, 100 do\n"
     "  if (i == 50 or i ~= 3) and not (i > 90) then c = c + 1 end\n"
     "  if i >= 10 and i <= 20 or i == 99 then d = d + i end\n"
     "end\n"
     "return c, d",
     COMPILED},
    {"a local captured by a closure is refused",
     "local x = 0\n"
     "local function g() x = x + 1 return x end\n"
     "for i = 1, 5 do x = x + i end\n"
     "return g(), x",
     REFUSED},
    {"a return inside the loop is refused",
     "local s = 0\n"
     "for i = 1, 5 do s = s + i if s > 3 then return s end end\n"
     "return -1",
     REFUSED},
    {"six live integer locals, more than the registers: each written back at the end",
     "local a, b, c, d, e, f = 1, 2, 3, 4, 5, 6\n"
     "for i = 1, 1000 do\n"
     "  a = a + i\n"
     "  b = b + a\n"
     "  c = c + b * 3\n"
     "  d = d - c\n"
     "  e = e + d\n"
     "  f = f + i * 6364136223846793005\n"
     "end\n"
     "return a, b, c, d, e, f, a + b + c + d + e + f",
     COMPILED},
    {"more live locals than registers, read-only and assigned, with two exits (a condition and a break)",
     "local k1, k2, k3, k4, k5 = 7, 11, 13, 17, 19\n"
     "local s, t, u = 0, 0, 0\n"
     "local n = 0\n"
     "while n < 700 do\n"
     "  n = n + 1\n"
     "  s = s + k1 * n + k2\n"
     "  t = t + k3 - s\n"
     "  u = u + k4 * k5\n"
     "  if t > 100000000000 then break end\n"
     "end\n"
     "return s, t, u, n, k1, k2, k3, k4, k5",
     COMPILED},
    {"nested for loops with a break from the inner one, and five locals updated in the outer one",
     "local x, y, z, w, v = 0, 1, 2, 3, 4\n"
     "for i = 1, 40 do\n"
     "  for j = 1, 30 do\n"
     "    x = x + i * j\n"
     "    if x > 50000 then break end\n"
     "    y = y + z\n"
     "  end\n"
     "  z = z + w - v\n"
     "  w = w + 1\n"
     "  v = v * 2 - w\n"
     "end\n"
     "return x, y, z, w, v",
     COMPILED},
    {"bitwise and, or, xor and not on positive, negative and large operands",
     "local s, t, u = 0, 0, 0\n"
     "local big = 9223372036854775807\n"
     "local lo = -9223372036854775807 - 1\n"
     "for i = 1, 200 do\n"
     "  local p = i * 1234567\n"
     "  local n = -i * 7654321\n"
     "  s = s + (p & n) + (p | n) + (p ~ n) + (~p)\n"
     "  t = t ~ (n & big) ~ (p | lo) ~ (lo & n)\n"
     "  u = u + ((n | big) & ~n) - ((p ~ big) | i)\n"
     "end\n"
     "return s, t, u",
     COMPILED},
    {"xorshift-style bitwise operators in a while loop",
     "local x, y, n = 88172645463325252, 362436069, 0\n"
     "while n < 500 do\n"
     "  x = x ~ (x << 13)\n"
     "  x = x ~ (x >> 7)\n"
     "  x = x ~ (x << 17)\n"
     "  y = (y & 0xFFFF) | (x & ~0xFFFF)\n"
     "  n = n + 1\n"
     "end\n"
     "return x, y, n",
     COMPILED},
    {"shifts with counts 0, 63, 64, 65, negative counts and the most negative integer",
     "local r = 0\n"
     "for i = 1, 40 do\n"
     "  r = r + (i << 0) + (i >> 0) + (i << 63) + (i >> 63) + (i << 64) + (i >> 64)\n"
     "  r = r + (i << -1) + (i >> -1) + (i << -63) + (i >> -63) + (i << -64) + (i >> -64)\n"
     "  r = r + (i << 65) + (i >> -65) + (-1 >> 1) + (-1 << 63) + (-1 >> 64)\n"
     "end\n"
     "local m = -9223372036854775807 - 1\n"
     "local v = -1234567\n"
     "r = r ~ (v << m) ~ (v >> m) ~ (v >> 9223372036854775807)\n"
     "return r",
     COMPILED},
    {"shift counts from -149 to 149 taken from the loop, and a shift count that is a local",
     "local acc = 0\n"
     "local c = -70\n"
     "for i = 1, 300 do\n"
     "  local k = i - 150\n"
     "  acc = acc ~ (-7 << k) ~ (-7 >> k) ~ (i << k) ~ (i >> k)\n"
     "  acc = acc ~ (acc << c) ~ (acc >> c)\n"
     "  c = c + 1\n"
     "  if c > 70 then c = -70 end\n"
     "end\n"
     "return acc, c",
     COMPILED},
    {"shifts and bitwise operators in conditions, and a bitwise operator on a loop variable inside a while",
     "local hits, j = 0, 0\n"
     "while j < 300 do\n"
     "  j = j + 1\n"
     "  if (j & 4) ~= 0 and (j >> 1) < 100 then hits = hits + 1 end\n"
     "  if ~j == -j - 1 and (j << 2) > 1000 then hits = hits + 1000 end\n"
     "end\n"
     "return hits, j",
     COMPILED},
    {"bitwise operators with a power added to an integer local after the takeover: the loop falls back and gives the interpreter's result",
     "local s, t = 0, 0\n"
     "for i = 1, 50 do\n"
     "  s = (s ~ i) & 0xFFFF\n"
     "  if i == 7 then t = t + (i ^ 2) end\n"
     "end\n"
     "return s, t",
     REFUSED},
    {"a bitwise operator on a float, even one with an integer value: refused",
     "local f = 2.0\n"
     "local s = 0\n"
     "for i = 1, 10 do s = s + (i | f) end\n"
     "return s",
     REFUSED},
    {"a float added to one of six integer locals after the takeover: refused, and the interpreter runs the loop",
     "local f = 0.5\n"
     "local a, b, c, d, e, g = 1, 2, 3, 4, 5, 6\n"
     "local s = 0\n"
     "for i = 1, 10 do a = a + i b = b + a if i == 6 then c = c + f end s = s + e + g end\n"
     "return a, b, c, d, e, g, s",
     REFUSED},
    {"float locals with the four operators, mixed with integers, and a float that the loop declares",
     "local x, y = 0.5, 1.0\n"
     "local n = 0\n"
     "for i = 1, 200 do\n"
     "  local t = x * 1.0001 + i / 7\n"
     "  x = t - y / (i + 0.5)\n"
     "  y = y * 0.999 + (i - 3) * 0.25 - 2 / i\n"
     "  n = n + 1\n"
     "end\n"
     "return x, y, n",
     COMPILED},
    {"float division by zero: inf, -inf and nan, with no error, as the interpreter gives them",
     "local zero, s, t, u = 0.0, 0.0, 0.0, 0.0\n"
     "local a, b, c, d = 1 / zero, -1 / zero, zero / zero, 1.0 / (zero * -1)\n"
     "for i = 1, 4 do\n"
     "  s = s + 1 / (zero + i - 1)\n"
     "  t = t + -1 / (zero + i - 1)\n"
     "  u = u + (zero + i - 1) / (zero + i - 1)\n"
     "end\n"
     "return a, b, c, d, s, t, u",
     COMPILED},
    {"comparisons of floats with nan and inf, and of -0.0 with 0.0",
     "local zero, nan, inf = 0.0, 0.0 / 0.0, 1.0 / 0.0\n"
     "local cnt = 0\n"
     "for i = 1, 10 do\n"
     "  local fi = i * 0.5\n"
     "  if nan < fi then cnt = cnt + 1 end\n"
     "  if nan <= fi then cnt = cnt + 2 end\n"
     "  if nan > fi then cnt = cnt + 4 end\n"
     "  if nan >= fi then cnt = cnt + 8 end\n"
     "  if nan == nan then cnt = cnt + 16 end\n"
     "  if nan ~= nan then cnt = cnt + 32 end\n"
     "  if inf > fi then cnt = cnt + 64 end\n"
     "  if fi < inf then cnt = cnt + 128 end\n"
     "  if -inf == -inf and fi ~= fi then cnt = cnt + 256 end\n"
     "  if fi == 2.5 then cnt = cnt + 512 end\n"
     "  if fi ~= 2.5 then cnt = cnt + 1024 end\n"
     "  if zero == -zero then cnt = cnt + 2048 end\n"
     "  if fi <= 2.5 and fi >= 1.0 or nan ~= 0.0 then cnt = cnt + 4096 end\n"
     "end\n"
     "return cnt",
     COMPILED},
    {"a power on positive, negative, zero, fractional, nan and inf operands, as the interpreter's pow",
     "local zero, nan, inf = 0.0, 0.0 / 0.0, 1.0 / 0.0\n"
     "local p, q, r, s, t, u = 0.0, 0.0, 0.0, 0.0, 0.0, 0.0\n"
     "for i = 1, 30 do\n"
     "  local b = (i - 15) * 0.5\n"
     "  local e = (i % 7) - 3.5\n"
     "  p = p + b ^ 2 + b ^ 3.0\n"
     "  q = q + (b + 0.0) ^ e\n"
     "  r = r + (zero - b) ^ 0.5 + 2 ^ e\n"
     "  s = s + zero ^ e + e ^ zero\n"
     "  t = t + inf ^ e + (-inf) ^ 3 + nan ^ e\n"
     "  u = u + b ^ inf + 1 ^ nan\n"
     "end\n"
     "return p, q, r, s, t, u",
     COMPILED},
    {"a loop that mixes a power with integer operations",
     "local h, w = 0, 0.0\n"
     "for i = 1, 50 do\n"
     "  h = h * 31 + i\n"
     "  w = w + (i ^ 2) * 0.5 + (h & 255) - i // 3 + 2 ^ -i\n"
     "end\n"
     "return h, w",
     COMPILED},
    {"a comparison of an integer with a float, exact as the interpreter's: compiled",
     "local c = 0\n"
     "for i = 1, 10 do if i < 2.5 then c = c + 1 end end\n"
     "return c",
     COMPILED},
    {"a float floor division: the floor of the quotient, as the interpreter's, compiled",
     "local c = 0.0\n"
     "for i = 1, 10 do c = c + (c + i) // 2.0 end\n"
     "return c",
     COMPILED},
    {"a while around an inner for whose limit is a float: the inner for runs compiled too",
     "local s, n, i = 0, 7.5, 0\n"
     "while i < 3 do i = i + 1 for j = 1, n / 2 do s = s + j end end\n"
     "return s",
     COMPILED},
    {"float for loops: a float start with the default step, a negative float step, an integer step with a float start, and a break",
     "local s, t, u, n = 0.0, 0.0, 0.0, 0\n"
     "for x = 0.5, 3 do s = s + x n = n + 1 end\n"
     "for x = 3.0, -1.0, -0.5 do t = t + x end\n"
     "for x = 0.25, 2.5, 1 do u = u + x * x if x > 1.9 then break end end\n"
     "return s, t, u, n",
     COMPILED},
    {"a float loop inside an integer loop, with a float limit from a local and a step of 0.1 (inexact sums)",
     "local lim, acc = 2.0, 0.0\n"
     "for i = 1, 40 do\n"
     "  for x = i * 0.25, lim + i / 8, 0.1 do acc = acc + x * i end\n"
     "  lim = lim + 0.05\n"
     "end\n"
     "return acc, lim",
     COMPILED},
    {"float loops with a nan start or limit: the first test of the interpreter runs the body once, the next test ends the loop",
     "local nan = 0.0 / 0.0\n"
     "local s, t, u = 0, 0, 0\n"
     "for i = 1, 30 do\n"
     "  for x = nan, 2.0 do s = s + 1 end\n"
     "  for x = 1.0, nan do t = t + 1 end\n"
     "  for x = nan, 2.0, -0.5 do u = u + 1 end\n"
     "end\n"
     "return s, t, u",
     COMPILED},
    {"integer loops with float limits: clipped to the integers, a nan limit or one on the wrong side does not run, huge limits break out",
     "local s, n = 0, 0\n"
     "for k = 1, 4 do\n"
     "  for j = 1, 2.5 do s = s + j end\n"
     "  for j = 10, 1.5 do s = s + 100 end\n"
     "  for j = 1, 1e300 do if j > 6 then break end s = s + j end\n"
     "  for j = 5, -1e300, -1 do if j < 2 then break end s = s + 1000 end\n"
     "  for j = 1, 0.0 / 0.0 do s = s + 10000 end\n"
     "  for j = 1, 1e300 do n = n + 1 if j == k then break end end\n"
     "end\n"
     "return s, n",
     COMPILED},
    {"an integer and a float compared exactly beyond 2^53 and 2^63, with nan, inf and -0.0 on either side",
     "local big, f53 = 9007199254740993, 9007199254740992.0\n"
     "local mx, f63 = 9223372036854775807, 9223372036854775808.0\n"
     "local mn = -9223372036854775807 - 1\n"
     "local nan, inf, z, c = 0.0 / 0.0, 1.0 / 0.0, 0, 0\n"
     "for i = 1, 20 do\n"
     "  local k = big + i - 20\n"
     "  if k < f53 then c = c + 1 end\n"
     "  if k <= f53 then c = c + 2 end\n"
     "  if k > f53 then c = c + 4 end\n"
     "  if k >= f53 then c = c + 8 end\n"
     "  if k == f53 then c = c + 16 end\n"
     "  if k ~= f53 then c = c + 32 end\n"
     "  if f53 < k then c = c + 64 end\n"
     "  if nan < k or k < nan or nan == k or nan >= k or k <= nan then c = c + 128 end\n"
     "  if inf > k and -inf < k and k ~= inf then c = c + 256 end\n"
     "  if mx < f63 and mn == -f63 and mx ~= f63 then c = c + 512 end\n"
     "  if mx >= f63 or mn > -f63 then c = c + 1024 end\n"
     "  if z == -0.0 and -0.0 == z then c = c + 2048 end\n"
     "  if (i - 10.5) < k then c = c + 4096 end\n"
     "end\n"
     "return c",
     COMPILED},
    {"mixed comparisons with the operators > >= ~= and the operands on both sides, in a while",
     "local a, t, n = 3, 0.0, 0\n"
     "while t < 5.5 do\n"
     "  t = t + 0.75\n"
     "  n = n + 1\n"
     "  if a > t and a >= t and not (a == t) and a ~= t and 2.5 < a + 0.0 then a = a + 1 end\n"
     "end\n"
     "return a, t, n",
     COMPILED},
    {"floor division and modulo of floats and of mixed operands, with negative, zero, nan and inf divisors, as the interpreter's",
     "local q, r, n1, n2 = 0.0, 0.0, 0.0, 0.0\n"
     "for i = 1, 40 do\n"
     "  local x = i * 0.7 - 9.0\n"
     "  q = q + x // 2 + x // -0.5 + i // 0.0 + (-x) // 3\n"
     "  r = r + x % 2 + x % -0.75 + (-x) % 3 + i % 0.0 + (3 - i) % 2.5\n"
     "  n1 = (-0.0) // 1.0 + n1 * 0.0\n"
     "  n2 = (-0.0) % 1.0 + n2 * 0.0\n"
     "end\n"
     "return q, r, n1, n2",
     COMPILED},
    {"a float loop that divides an integer by zero: the deopt of the statement, with the float accumulator written back",
     "local d, s = 4, 0.0\n"
     "for x = 1.0, 9.0 do d = d - 1 s = s + 100 // d end\n"
     "return s",
     DEOPT},
    {"a numeric for whose start is an integer on some entries and a float on others: code of one kind is not entered with the other",
     "local s = 0\n"
     "for k = 1, 6 do\n"
     "  local a = (k < 4) and 0.5 or 1\n"
     "  for x = a, 3 do s = s + x end\n"
     "end\n"
     "return s",
     ANY},
    // The LuaJIT 3.0 syntax (docs/notes/luajit.md): `continue` is a jump to the end of the body (the condition of a repeat, the
    // increment of a for), `c ? a : b` with two numbers of one kind is a branch that leaves its value in RAX, `~>>` is sar, and a
    // compound assignment is the assignment the parser writes out (`a[k] += 1` reads and stores the array part).
    {"continue in numeric for, while and repeat loops, nested",
     "local c, w, r, j, i = 0, 0, 0, 0, 0\n"
     "for k = 1, 3000 do\n"
     "  if k % 3 == 0 then continue end\n"
     "  for m = 1, 5 do if m == k % 5 then continue end c += m end\n"
     "end\n"
     "while i < 1000 do i += 1 if i % 4 == 1 then continue end w += 1 end\n"
     "repeat j += 1 if j % 2 == 0 then continue end r += j until j >= 999\n"
     "for x = 1.0, 100.0 do if x % 2 == 0 then continue end r -= 1 end\n"
     "return c, w, r",
     COMPILED},
    {"a conditional expression as a value, integers and floats",
     "local s, f, m = 0, 0.0, 0\n"
     "for i = -1000, 3000 do\n"
     "  local x = i % 1000\n"
     "  s += x < 100 ? 100 : x > 900 ? 900 : x\n"
     "  f += i % 3 == 0 ? 0.5 : 1.5\n"
     "  m = (i * 7919) % 10007 > m ? (i * 7919) % 10007 : m\n"
     "end\n"
     "return s, f, m",
     COMPILED},
    {"a conditional expression whose values are an integer and a float on the first iteration, a float local after it",
     "local s = 0\n"
     "for i = 1, 10 do s = i % 2 == 0 ? s + 1 : s + 0.5 end\n"
     "return s",
     ANY},
    {"a conditional expression as the right operand of an operator",
     "local s = 0\n"
     "for i = 1, 10 do s = s + (i % 2 == 0 ? 1 : 2) end\n"
     "return s",
     COMPILED},
    {"a conditional expression whose values differ in kind on every iteration: refused",
     "local s, t = 0, 0\n"
     "for i = 1, 10 do t = i % 2 == 0 ? i : 0.5 s = s + t end\n"
     "return s, t",
     REFUSED},
    {"the arithmetic shift ~>> with counts beyond 63 and negative ones",
     "local acc = 0\n"
     "for i = -2000, 2000 do acc = acc ~ (i * 1234567 ~>> (i % 140 - 70)) end\n"
     "return acc, -8 ~>> 1, 8 ~>> -1, (-1) ~>> 200, math.mininteger ~>> 63",
     COMPILED},
    {"compound assignment to locals",
     "local s, b, f = 0, 1, 1.0\n"
     "for i = 1, 20000 do s += i % 7 b ~= i b <<= 1 b &= 0xffff f *= 1.0001 s -= 1 end\n"
     "return s, b, f",
     COMPILED},
};

// The generated loops: integer statements and expressions over three locals and the loop variable, with wraparound, nested ifs and
// while loops, and conditions. Every one is in the subset, so each must compile and run, and must give the interpreter's results.
struct Rng {
  unsigned long long s;
  unsigned next() {
    s = s * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<unsigned>(s >> 33);
  }
  int pick(int n) { return static_cast<int>(next() % static_cast<unsigned>(n)); }
};

// Set for the batch of programs with the bitwise operators (the other batch is generated as before, the same programs).
static bool gen_bits = false;
static bool gen_float = false;  // the batch of float programs (gen_float_program)

static std::string gen_expr(Rng& r, int depth) {
  static const char* vars[] = {"a", "b", "c", "i"};
  if (depth <= 0 || r.pick(3) == 0) {
    switch (r.pick(4)) {
      case 0: return vars[r.pick(4)];
      case 1: return std::to_string(r.pick(20) - 10);
      case 2: return "9223372036854775807";
      default: return std::to_string(r.next() % 100000u);
    }
  }
  switch (gen_bits ? r.pick(12) : r.pick(6)) {
    case 0: return "(" + gen_expr(r, depth - 1) + " + " + gen_expr(r, depth - 1) + ")";
    case 1: return "(" + gen_expr(r, depth - 1) + " - " + gen_expr(r, depth - 1) + ")";
    case 2: return "(" + gen_expr(r, depth - 1) + " * " + gen_expr(r, depth - 1) + ")";
    case 3: return "(-" + gen_expr(r, depth - 1) + ")";
    case 4: return "(" + gen_expr(r, depth - 1) + " * 6364136223846793005)";
    case 5: {  // floor division and modulo by a constant that is not zero (-1 included): no zero divisor, so no deopt
      static const char* divisors[] = {"-1", "2", "-3", "7", "-7", "1", "-2", "9223372036854775807"};
      return "(" + gen_expr(r, depth - 1) + (r.pick(2) ? " // " : " % ") + divisors[r.pick(8)] + ")";
    }
    case 6: return "(" + gen_expr(r, depth - 1) + " & " + gen_expr(r, depth - 1) + ")";
    case 7: return "(" + gen_expr(r, depth - 1) + " | " + gen_expr(r, depth - 1) + ")";
    case 8: return "(" + gen_expr(r, depth - 1) + " ~ " + gen_expr(r, depth - 1) + ")";
    case 9:  // a shift by a constant count from -70 to 70, or by a generated one (which is often 64 or more, or negative)
      return "(" + gen_expr(r, depth - 1) + " << " + (r.pick(2) ? "(" + std::to_string(r.pick(141) - 70) + ")" : gen_expr(r, 1)) + ")";
    case 10:
      return "(" + gen_expr(r, depth - 1) + " >> " + (r.pick(2) ? "(" + std::to_string(r.pick(141) - 70) + ")" : gen_expr(r, 1)) + ")";
    default: return "(~" + gen_expr(r, depth - 1) + ")";
  }
}

static std::string gen_cond(Rng& r, int depth) {
  static const char* ops[] = {"<", "<=", ">", ">=", "==", "~="};
  if (depth > 0 && r.pick(4) == 0) {
    switch (r.pick(3)) {
      case 0: return "(" + gen_cond(r, depth - 1) + " and " + gen_cond(r, depth - 1) + ")";
      case 1: return "(" + gen_cond(r, depth - 1) + " or " + gen_cond(r, depth - 1) + ")";
      default: return "(not (" + gen_cond(r, depth - 1) + "))";  // not (a < b), not `not a < b` (that is (not a) < b)
    }
  }
  return gen_expr(r, 2) + " " + ops[r.pick(6)] + " " + gen_expr(r, 2);
}

static std::string gen_stmt(Rng& r, int depth, int& wcount) {
  static const char* targets[] = {"a", "b", "c"};
  switch (depth > 0 ? r.pick(6) : r.pick(3)) {
    case 0:
    case 1: return std::string(targets[r.pick(3)]) + " = " + gen_expr(r, 3) + "\n";
    case 2: {
      std::string t = "t" + std::to_string(wcount);
      ++wcount;
      return "local " + t + " = " + gen_expr(r, 2) + " b = b + " + t + "\n";
    }
    case 3:
      return "if " + gen_cond(r, 2) + " then " + gen_stmt(r, depth - 1, wcount) + " else " + gen_stmt(r, depth - 1, wcount) + " end\n";
    case 4: {
      // a while with its own counter, so that it ends
      std::string w = "w" + std::to_string(wcount);
      ++wcount;
      return "do local " + w + " = 0 while " + w + " < " + std::to_string(1 + r.pick(4)) + " do " + w + " = " + w + " + 1 " +
             gen_stmt(r, depth - 1, wcount) + " end end\n";
    }
    default:
      if (r.pick(3) == 0) return "if " + gen_cond(r, 1) + " then break end\n";
      return gen_stmt(r, depth - 1, wcount);
  }
}

static std::string gen_program(Rng& r) {
  int wcount = 0;
  std::string body;
  int n = 2 + r.pick(4);
  for (int k = 0; k < n; ++k) body += gen_stmt(r, 2, wcount);
  std::string loop = "for i = 1, " + std::to_string(3 + r.pick(40)) + " do\n" + body + "end\n";
  if (r.pick(2)) loop = "for i = 1, " + std::to_string(2 + r.pick(20)) + " do\n" + "for j = 1, 3 do\n" + body + "end\nend\n";
  return "local a, b, c = " + std::to_string(r.next()) + ", " + std::to_string(r.pick(100) - 50) + ", 9223372036854775807\n" +
         loop + "return a, b, c";
}

// The generated float programs: float locals x, y, z (assigned floats only), an integer local n and the loop variable i. The integers
// meet floats in arithmetic, `/` and `^` (which give floats), and a comparison is between two floats (the integer against a float is
// refused, see the cases), so every loop is in the subset and must compile. The divisors of the integer operations are constants that
// are not zero, so no deopt.
static std::string gen_iexpr(Rng& r, int depth) {
  if (depth <= 0 || r.pick(3) == 0) {
    switch (r.pick(3)) {
      case 0: return r.pick(2) ? "i" : "n";
      case 1: return std::to_string(r.pick(20) - 10);
      default: return "9223372036854775807";
    }
  }
  switch (r.pick(5)) {
    case 0: return "(" + gen_iexpr(r, depth - 1) + " + " + gen_iexpr(r, depth - 1) + ")";
    case 1: return "(" + gen_iexpr(r, depth - 1) + " * " + gen_iexpr(r, depth - 1) + ")";
    case 2: {
      static const char* divisors[] = {"-1", "2", "-3", "7", "9223372036854775807"};
      return "(" + gen_iexpr(r, depth - 1) + " // " + divisors[r.pick(5)] + ")";
    }
    case 3: return "(-(" + gen_iexpr(r, depth - 1) + "))";
    default: return "(" + gen_iexpr(r, depth - 1) + " % 5)";
  }
}

static std::string gen_fexpr(Rng& r, int depth) {
  static const char* leaves[] = {"x", "y", "z", "0.0", "-0.0", "0.5", "-2.25", "3.0", "1e300", "-1e-300", "7.75", "1.0"};
  static const char* ops[] = {" + ", " - ", " * ", " / ", " ^ "};
  if (depth <= 0 || r.pick(3) == 0) return leaves[r.pick(12)];
  switch (r.pick(7)) {
    case 0: case 1: case 2: case 3: return "(" + gen_fexpr(r, depth - 1) + ops[r.pick(5)] + gen_fexpr(r, depth - 1) + ")";
    case 4: return "(-(" + gen_fexpr(r, depth - 1) + "))";
    case 5: return "(" + gen_iexpr(r, 2) + ops[r.pick(5)] + gen_fexpr(r, depth - 1) + ")";  // an integer and a float
    default: return "(" + gen_iexpr(r, 2) + (r.pick(2) ? " / " : " ^ ") + gen_iexpr(r, 2) + ")";  // integers, a float result
  }
}

static std::string gen_fcond(Rng& r, int depth) {
  static const char* ops[] = {"<", "<=", ">", ">=", "==", "~="};
  if (depth > 0 && r.pick(4) == 0) {
    switch (r.pick(3)) {
      case 0: return "(" + gen_fcond(r, depth - 1) + " and " + gen_fcond(r, depth - 1) + ")";
      case 1: return "(" + gen_fcond(r, depth - 1) + " or " + gen_fcond(r, depth - 1) + ")";
      default: return "(not (" + gen_fcond(r, depth - 1) + "))";
    }
  }
  return gen_fexpr(r, 2) + " " + ops[r.pick(6)] + " " + gen_fexpr(r, 2);
}

static std::string gen_fstmt(Rng& r, int depth, int& wcount) {
  switch (depth > 0 ? r.pick(6) : r.pick(4)) {
    case 0: return "x = " + gen_fexpr(r, 3) + "\n";
    case 1: return "y = " + gen_fexpr(r, 3) + " z = z + " + gen_fexpr(r, 2) + "\n";
    case 2: return "n = n + " + gen_iexpr(r, 2) + "\n";
    case 3: {
      std::string t = "t" + std::to_string(wcount);
      ++wcount;
      return "local " + t + " = " + gen_fexpr(r, 2) + " x = x + " + t + "\n";
    }
    case 4:
      return "if " + gen_fcond(r, 2) + " then " + gen_fstmt(r, depth - 1, wcount) + " else " + gen_fstmt(r, depth - 1, wcount) + " end\n";
    default: {
      std::string w = "w" + std::to_string(wcount);
      ++wcount;
      return "do local " + w + " = 0 while " + w + " < " + std::to_string(1 + r.pick(4)) + " do " + w + " = " + w + " + 1 " +
             gen_fstmt(r, depth - 1, wcount) + " end end\n";
    }
  }
}

static std::string gen_float_program(Rng& r) {
  static const char* init[] = {"0.5", "-0.0", "2.25", "-3.0", "0.0", "1e300"};
  int wcount = 0;
  std::string body;
  int n = 2 + r.pick(3);
  for (int k = 0; k < n; ++k) body += gen_fstmt(r, 2, wcount);
  std::string loop = "for i = 1, " + std::to_string(3 + r.pick(30)) + " do\n" + body + "end\n";
  if (r.pick(2)) loop = "for i = 1, " + std::to_string(2 + r.pick(10)) + " do\n" + "for j = 1, 3 do\n" + body + "end\nend\n";
  return "local x, y, z = " + std::string(init[r.pick(6)]) + ", " + init[r.pick(6)] + ", " + init[r.pick(6)] + "\nlocal n = 0\n" +
         loop + "return x, y, z, n";
}

// The batch of mixed programs (gen_mixed_program): integer and float locals in one loop, the comparisons and the arithmetic of an
// integer with a float (also // and %), float loops with constant steps whose starts and limits are bounded or nan, and integer loops
// with float limits. Every one is in the subset: no bitwise operator on a float, and no integer division by a constant that is zero.
static bool gen_mixed = false;
static bool mixed_in_float = false;  // generating the body of a float loop, whose variable t is in scope

static std::string gen_mint(Rng& r, int depth) {
  static const char* leaves[] = {"a", "b", "i"};
  if (depth <= 0 || r.pick(3) == 0) {
    switch (r.pick(3)) {
      case 0: return leaves[r.pick(3)];
      case 1: return std::to_string(r.pick(20) - 10);
      default: return "9007199254740993";
    }
  }
  static const char* ops[] = {" + ", " - ", " * "};
  switch (r.pick(4)) {
    case 0:
    case 1: {
      std::string l = gen_mint(r, depth - 1);
      std::string op = ops[r.pick(3)];
      return "(" + l + op + gen_mint(r, depth - 1) + ")";
    }
    case 2: {
      std::string l = gen_mint(r, depth - 1);
      std::string op = r.pick(2) ? " // " : " % ";
      return "(" + l + op + (r.pick(2) ? "-3" : "7") + ")";
    }
    default: return "(-(" + gen_mint(r, depth - 1) + "))";
  }
}

static std::string gen_mflt(Rng& r, int depth) {
  static const char* leaves[] = {"x", "y", "0.5", "-2.25", "3.0", "-0.0", "1e300", "7.75", "nan", "inf"};
  static const char* ops[] = {" + ", " - ", " * ", " / ", " // ", " % ", " ^ "};
  if (depth <= 0 || r.pick(3) == 0) {
    if (mixed_in_float && r.pick(4) == 0) return "t";
    return leaves[r.pick(10)];
  }
  switch (r.pick(4)) {
    case 0:
    case 1: {
      std::string l = gen_mflt(r, depth - 1);
      std::string op = ops[r.pick(7)];
      return "(" + l + op + gen_mflt(r, depth - 1) + ")";
    }
    case 2: {  // an integer and a float
      std::string l = gen_mint(r, 2);
      std::string op = ops[r.pick(7)];
      return "(" + l + op + gen_mflt(r, depth - 1) + ")";
    }
    default: return "(-(" + gen_mflt(r, depth - 1) + "))";
  }
}

static std::string gen_mcond(Rng& r) {
  static const char* ops[] = {"<", "<=", ">", ">=", "==", "~="};
  std::string l = r.pick(2) ? gen_mint(r, 2) : gen_mflt(r, 2);
  std::string op = ops[r.pick(6)];
  std::string rhs = r.pick(2) ? gen_mint(r, 2) : gen_mflt(r, 2);
  return l + " " + op + " " + rhs;
}

static std::string gen_mstmt(Rng& r, int depth, int& wcount) {
  switch (depth > 0 ? r.pick(8) : r.pick(3)) {
    case 0: return "a = " + gen_mint(r, 3) + "\n";
    case 1: return "x = " + gen_mflt(r, 3) + "\n";
    case 2: {
      std::string bi = gen_mint(r, 2);
      std::string yf = gen_mflt(r, 2);
      return "b = b + " + bi + " y = y + " + yf + "\n";
    }
    case 3: {
      std::string c = gen_mcond(r);
      std::string th = gen_mstmt(r, depth - 1, wcount);
      std::string el = gen_mstmt(r, depth - 1, wcount);
      return "if " + c + " then " + th + " else " + el + " end\n";
    }
    case 4: {  // a float local of a block, added to y
      std::string w = "w" + std::to_string(wcount++);
      return "do local " + w + " = " + gen_mflt(r, 2) + " y = y + " + w + " end\n";
    }
    case 5: {  // an integer loop with a float limit (nan, or a small number of iterations)
      std::string j = "j" + std::to_string(wcount++);
      std::string bound = gen_mflt(r, 2);
      std::string body = gen_mstmt(r, depth - 1, wcount);
      return "for " + j + " = 1, (" + bound + ") * 0.0 + " + std::to_string(1 + r.pick(3)) + ".0 do " + body + "end\n";
    }
    case 6: {  // a float loop with a constant step; its start and limit are bounded (or nan), its body is the same kind of statements
      if (mixed_in_float) return "x = " + gen_mflt(r, 3) + "\n";
      static const char* steps[] = {"0.5", "-0.25", "1", "-1", "2.0"};
      static const char* starts[] = {"0.5", "-1.0", "2.0"};
      static const char* limits[] = {"3.0", "-2.0", "0.5"};
      mixed_in_float = false;
      std::string lo = "(" + gen_mflt(r, 1) + ") * 0.0 + " + starts[r.pick(3)];
      std::string hi = "(" + gen_mflt(r, 1) + ") * 0.0 + " + limits[r.pick(3)];
      mixed_in_float = true;
      std::string body = gen_mstmt(r, depth - 1, wcount);
      mixed_in_float = false;
      return "for t = " + lo + ", " + hi + ", " + steps[r.pick(5)] + " do\n" + body + "end\n";
    }
    default: {  // a while with an integer counter
      std::string w = "w" + std::to_string(wcount++);
      std::string bound = std::to_string(1 + r.pick(4));
      return "do local " + w + " = 0 while " + w + " < " + bound + " do " + w + " = " + w + " + 1 " +
             gen_mstmt(r, depth - 1, wcount) + " end end\n";
    }
  }
}

static std::string gen_mixed_program(Rng& r) {
  static const char* ints[] = {"0", "7", "-3"};
  static const char* flts[] = {"0.5", "-0.0", "2.25", "-3.0", "0.0", "1e300"};
  int wcount = 0;
  std::string body;
  int n = 2 + r.pick(3);
  for (int k = 0; k < n; ++k) body += gen_mstmt(r, 2, wcount);
  std::string upper = std::to_string(3 + r.pick(20));
  std::string loop = "for i = 1, " + upper + " do\n" + body + "end\n";
  std::string a0 = ints[r.pick(3)], b0 = ints[r.pick(3)], x0 = flts[r.pick(6)], y0 = flts[r.pick(6)];
  return "local a, b = " + a0 + ", " + b0 + "\n" + "local x, y = " + x0 + ", " + y0 + "\n" + "local nan, inf = 0.0 / 0.0, 1.0 / 0.0\n" +
         loop + "return a, b, x, y";
}

// The batch of programs with calls (gen_call_program): a loop in a function that calls global functions (integers, floats, nil, and a
// function that replaces another global), local functions of the chunk, in statements of several shapes. The interpreter's result.
static bool gen_call = false;

static std::string gen_call_program(Rng& r) {
  static const char* stmts[] = {
      "a = a + f1(i)",          "b = f2(i) + b",        "c = c + f2(i)",         "a = f1(b) - a",
      "local t = f2(i) b = t + b", "f1(i)",             "if f1(i) > 20 then a = a + 1 end",
      "c = f2(a) * 0.5 + c",    "b = f3(i)",            "a = a + f3(i) * 2",     "a = a + g1(i) + i",
      "c = c + g2(c)",          "b = b + f4(i)",        "a = a + f4(a) - b",     "c = c * 0.5 + f2(b)",
      "a = a + math.abs(f1(i))", "a = g1(a) + a"};
  int nst = 1 + r.pick(3);
  std::string body;
  for (int k = 0; k < nst; ++k) body += "    " + std::string(stmts[r.pick(static_cast<int>(sizeof stmts / sizeof stmts[0]))]) + "\n";
  std::string code =
      "calls = 0\n"
      "function f1(x) calls = calls + 1 return x * 3 - 1 end\n"
      "function f2(x) calls = calls + 1 if x % 3 == 0 then return x * 0.5 end return x + 1 end\n"
      "function f3(x) calls = calls + 1 if x > 7 then return nil end return x end\n"
      "function f4(x) if x == 6 then f1 = function(y) return y + 100 end end return x end\n"
      "local function g1(x) return x % 4 end\n"
      "local g2 = function(y) return y * 0.25 end\n"
      "local function run()\n"
      "  local a, b, c = " + std::to_string(r.pick(5)) + ", " + std::to_string(r.pick(5)) + ", 0.5\n"
      "  for i = 1, " + std::to_string(5 + r.pick(36)) + " do\n" + body +
      "  end\n"
      "  return a, b, c\n"
      "end\n"
      "local ok, x, y, z = pcall(run)\n"
      "return ok, x, y, z, calls";
  return code;
}

// ---- table elements (docs/notes/ast.md, "JIT"): the array part -----------------------------------------------------------------------
// The JIT on for the table cases: as jit_on, and an index node specializes at its first evaluation (feedback_warm 1), so the loop it is
// in, compiled at its first edge, has the nodes it reads and writes. The default (2) leaves such a loop refused, as the node is not
// specialized yet, which the refusal counts; the driver's configurations run with that default.
static void jit_on_tables(State& S) {
  jit_on(S);
  S.feedback_warm = 1;
}

// What the counters must say about a table case: TOK, compiled and entered, with no refusal; TDEOPT, the same and with a deopt (an
// element outside the array part, a hole, a metatable, a kind other than the one read, or a store that grows the table); TREF, refused
// (a table element read into a local, a key that is not an integer, a table built in the loop, a number indexed). Each agrees with the
// interpreter.
// TFIN: compiled, and left for the interpreter (the code need not have ended the loop). TLOK, TLDEOPT: as TOK and TDEOPT, for a loop
// that reads an element into a local; with TFIN, these are refused in a count run (the JIT's own counters, NFCAST_JIT_COUNT).
// TGROW: compiled and entered, and the stores outside the array part (an append, a grow, the hash part) are made by the code's
// helper with no deopt (Stats::jit_grows); a count run keeps the deopt (TDEOPT). TGROWD: the same with deopts of other operations.
// TLGROW: as TGROW, with a length read into a local (refused in a count run).
// TCOLD: compiled and not refused, and left at a table access that had not run when the loop was compiled, which is no bailout
// (docs/notes/ast.md, "Cold code"; refused in a count run).
enum TabExpect { TOK, TDEOPT, TREF, TFIN, TLOK, TLDEOPT, TGROW, TGROWD, TLGROW, TCOLD };
struct TabCase {
  const char* name;
  const char* code;
  TabExpect want;
};

static const TabCase tab_cases[] = {
    {"booleans: a store loop that grows the table, then the sieve over it, and a count",
     "local a = {}\n"
     "for i = 1, 200 do a[i] = true end\n"
     "local i = 2\n"
     "while i * i <= 200 do\n"
     "  if a[i] then\n"
     "    local j = i * i\n"
     "    while j <= 200 do a[j] = false j = j + i end\n"
     "  end\n"
     "  i = i + 1\n"
     "end\n"
     "local c = 0\n"
     "for k = 2, 200 do if a[k] then c = c + 1 end end\n"
     "return c",
     TGROW},
    {"the benchmark's sieve with n = 2000 (its keys start at 2, so they sit in the hash part and every access is a deopt)",
     "local function sieve(n)\n"
     "  local a = {}\n"
     "  for i = 2, n do a[i] = true end\n"
     "  local i = 2\n"
     "  while i * i <= n do\n"
     "    if a[i] then\n"
     "      local j = i * i\n"
     "      while j <= n do\n"
     "        a[j] = false\n"
     "        j = j + i\n"
     "      end\n"
     "    end\n"
     "    i = i + 1\n"
     "  end\n"
     "  local c = 0\n"
     "  for k = 2, n do\n"
     "    if a[k] then c = c + 1 end\n"
     "  end\n"
     "  return c\n"
     "end\n"
     "return sieve(2000)",
     TDEOPT},
    {"floats: an element compared with a float constant",
     "local a = {}\n"
     "for i = 1, 50 do a[i] = i * 0.5 end\n"
     "local c = 0\n"
     "for i = 1, 50 do if a[i] < 10.0 then c = c + 1 end end\n"
     "return c",
     TGROW},
    {"booleans: stores of constants, a copy of an element, and a hole read as false",
     "local a = {}\n"
     "for i = 1, 6 do a[i] = false end\n"
     "for i = 2, 6, 2 do a[i] = true end\n"
     "a[3] = nil\n"
     "local c = 0\n"
     "for i = 1, 6 do if a[i] then c = c + 1 end end\n"
     "for i = 2, 6 do a[i] = a[i - 1] end\n"
     "local d = 0\n"
     "for i = 1, 6 do if a[i] then d = d + 1 end end\n"
     "return c, d",
     TDEOPT},
    {"reads past the array part, and a key in the hash part",
     "local a = {}\n"
     "for i = 1, 5 do a[i] = true end\n"
     "a[8] = true\n"
     "local c = 0\n"
     "for i = 1, 10 do if a[i] then c = c + 1 end end\n"
     "return c",
     TDEOPT},
    {"a metatable's __index answers the reads the table does not hold",
     "local a = setmetatable({}, {__index = function(t, k) return k % 2 == 0 end})\n"
     "local c = 0\n"
     "for i = 1, 10 do if a[i] then c = c + 1 end end\n"
     "return c",
     TDEOPT},
    {"a store into a table with a metatable goes through __newindex (which stores nothing): the store node is generic, the loop refused",
     "local a = setmetatable({}, {__newindex = function(t, k, v) end})\n"
     "for i = 1, 5 do a[i] = true end\n"
     "local c = 0\n"
     "for i = 1, 5 do if a[i] then c = c + 1 end c = c + 0 end\n"
     "return c",
     TREF},
    {"an element of another kind than the comparison reads it as (floats stored between the entries of the loop)",
     "local a = {}\n"
     "for i = 1, 10 do a[i] = i end\n"
     "local c = 0\n"
     "for r = 1, 3 do\n"
     "  for i = 1, 10 do if a[i] < 5 then c = c + 1 end end\n"
     "  for i = 1, 10 do a[i] = i + 0.5 end\n"
     "end\n"
     "return c",
     TGROW},
    // An element read into a local: the code reads the kind the table's first element has when the loop is compiled, and an element
    // of another kind (or a key outside the array part) leaves the code for the rest of the iteration (a FINISH site), which the
    // interpreter runs from the statement.
    {"a sum of elements: the read goes to a local",
     "local a = {}\n"
     "for i = 1, 10 do a[i] = i end\n"
     "local s = 0\n"
     "for i = 1, 10 do s = s + a[i] end\n"
     "return s",
     TLOK},
    {"sums, a dot product and a maximum over integer and float arrays",
     "local ai, af = {}, {}\n"
     "for i = 1, 200 do ai[i] = (i * 37) % 101 af[i] = i * 0.25 end\n"
     "local s, d, m, f = 0, 0.0, ai[1], 0.0\n"
     "for i = 1, 200 do\n"
     "  s = s + ai[i] * ai[201 - i]\n"
     "  d = d + af[i] * af[i] + ai[i] * 0.5 + af[i] * ai[i]\n"
     "  local x = ai[i]\n"
     "  if x > m then m = x end\n"
     "  local y, z = af[i], ai[i]\n"
     "  f = f + y / (z + 1)\n"
     "end\n"
     "return s, d, m, f",
     TLOK},
    {"an integer element beside a float operand is converted; beside an integer it stays an integer",
     "local a = {1, 2, 9007199254740993, 4, -5}\n"
     "local f, n = 0.5, 0\n"
     "for i = 1, 5 do f = f + a[i] n = n + a[i] * 3 f = f * 1.5 - a[i] / 2 end\n"
     "return f, n",
     TLOK},
    {"an element of another kind in the middle: the interpreter finishes the iteration, and the loop is taken over again",
     "local a = {}\n"
     "for i = 1, 300 do a[i] = i end\n"
     "a[100] = 2.5 a[200] = '7'\n"
     "local s, n = 0.0, 0\n"
     "for i = 1, 300 do\n"
     "  local x = a[i]\n"
     "  if x == i then n = n + 1 end\n"
     "  s = s + x * 0.5\n"
     "end\n"
     "return s, n",
     TLDEOPT},
    {"a hole read into a local: the interpreter raises the error",
     "local a = {}\n"
     "for i = 1, 300 do a[i] = i end\n"
     "a[250] = nil\n"
     "local s = 0\n"
     "for i = 1, 300 do s = s + a[i] end\n"
     "return s",
     TLDEOPT},
    {"elements past the array part and of a table with __index, read into locals: after four the loop is the interpreter's",
     "local a = {}\n"
     "for i = 1, 100 do a[i] = i end\n"
     "setmetatable(a, {__index = function(t, k) return k * 2 end})\n"
     "local s = 0\n"
     "for i = 1, 120 do local x = a[i] s = s + x end\n"
     "return s",
     TFIN},
    {"a float array summed into an integer local in a branch that has not run: the code leaves there, and the local is a float when the loop is compiled again",
     "local a = {}\n"
     "for i = 1, 100 do a[i] = i * 0.5 end\n"
     "local s, t = 0, 0\n"
     "for i = 1, 100 do s = s + a[i] if i > 50 then t = t + a[i] end end\n"
     "return s, t",
     TCOLD},
    {"an element read after a call in its statement is refused; before it, or in the call's arguments, it is not",
     "local function f(x) return x + 1 end\n"
     "local a = {}\n"
     "for i = 1, 100 do a[i] = i end\n"
     "local s, t = 0, 0\n"
     "for i = 1, 100 do s = s + f(i) + a[i] end\n"
     "for i = 1, 100 do t = a[i] + f(a[101 - i]) + t end\n"
     "return s, t",
     TREF},
    {"a table element at a float key is refused",
     "local a = {}\n"
     "for i = 1, 8 do a[i] = true end\n"
     "local c = 0\n"
     "for i = 1, 4 do if a[i * 0.5] then c = c + 1 end end\n"
     "return c",
     TREF},
    {"a number indexed in a loop (after its first iteration): the access has not run, the code leaves at it and the interpreter raises the error",
     "local n = 5\n"
     "local c = 0\n"
     "for i = 1, 3 do if i > 1 and n[i] then c = c + 1 end end\n"
     "return c",
     TCOLD},
    {"a table built in the loop, with a store and a read at keys that go to the hash part: the read is the interpreter's",
     "local c = 0\n"
     "for i = 1, 3 do local t = {} t[i] = i if t[i] then c = c + 1 end end\n"
     "return c",
     TFIN},
    {"a length read after a call in its operation, whose callee appends to the table: refused, the callee runs first",
     "local T = {1, 2, 3}\n"
     "local function f(i) T[#T + 1] = i return i end\n"
     "local function sum(t, n) local s = 0 for i = 1, n do local a = f(i) + #t s = s + a end return s end\n"
     "return sum(T, 200)",
     TREF},
    {"an element read after a call in a comparison, whose callee stores it: refused, the callee runs first",
     "local T = {1, 2, 3}\n"
     "local function f(i) T[2] = T[2] + i return i end\n"
     "local function count(t, n) local s = 0 for i = 1, n do if f(i) + 2 == t[2] then s = s + 1 end end return s end\n"
     "return count(T, 50)",
     TREF},
    // ---- tables made in the loop, tables as values of locals, fields (docs/notes/ast.md, "Tables made in the loop", "Fields") ----
    {"a constructor in a local of the loop: its elements read and stored",
     "local s = 0\n"
     "for i = 1, 300 do local p = {i, i * 2, 7} p[3] = p[1] + p[2] s = s + p[3] end\n"
     "return s",
     TLOK},
    {"an empty constructor, stores that grow it, an append and its length",
     "local m = 0\n"
     "for i = 1, 200 do local q = {} q[1] = i q[2] = i + 1 q[#q + 1] = 0 m = m + #q + q[2] end\n"
     "return m",
     TLGROW},
    {"an array filled with constructors, read back through a local",
     "local pts = {}\n"
     "for i = 1, 200 do pts[i] = {i, 200 - i} end\n"
     "local t = 0\n"
     "for i = 1, 200 do local p = pts[i] t = t + p[1] * 2 - p[2] end\n"
     "return t, #pts, pts[200][1], pts[1][2]",
     TLGROW},
    {"floats and integers in one constructor, and a float beside them",
     "local s, w = 0.0, 0\n"
     "for i = 1, 300 do local p = {i * 0.5, i, 0.25} s = s + p[1] + p[2] + p[3] w = w + p[2] end\n"
     "return s, w",
     TLOK},
    {"nil, booleans and tables among the items: lengths, truths and elements of elements",
     "local c, s = 0, 0\n"
     "for i = 1, 200 do\n"
     "  local a = {i, i + 1}\n"
     "  local b = {true, false, nil, a, i}\n"
     "  if b[1] then c = c + 1 end\n"
     "  if b[2] then c = c + 100 end\n"
     "  s = s + #b + b[4][2] + b[5]\n"
     "end\n"
     "return c, s",
     TLOK},
    {"a constructor with keys: the fields read and written, and the order of the keys as the interpreter builds them",
     "local r, s = {}, 0.0\n"
     "for i = 1, 200 do\n"
     "  local p = {b = i, a = i * 0.5, c = 3, i}\n"
     "  p.b = p.b + 1\n"
     "  p.a = p.a * 2\n"
     "  s = s + p.a + p.b + p.c + p[1]\n"
     "  r[i] = p\n"
     "end\n"
     "local o = ''\n"
     "for k, v in pairs(r[7]) do o = o .. tostring(k) .. '=' .. tostring(v) .. ' ' end\n"
     "return s, o, #r",
     TLGROW},
    {"fields of a table that is a local outside the loop: an integer and a float, read and written",
     "local acc = {n = 0, s = 0.5}\n"
     "for i = 1, 300 do acc.n = acc.n + 1 acc.s = acc.s + i * 0.5 if acc.n > 100 then acc.s = acc.s - 1 end end\n"
     "return acc.n, acc.s",
     TLOK},
    {"a field that is added in the loop, set to nil and added again; one that is never there",
     "local t, c = {}, 0\n"
     "for i = 1, 100 do\n"
     "  if i % 3 == 0 then t.k = nil else t.k = i end\n"
     "  if t.k then c = c + 1 end\n"
     "  if t.none then c = c + 1000 end\n"
     "end\n"
     "return c, t.k",
     TLGROW},
    {"fields of a table with a metatable: an existing field is written in place, a missing one goes to __newindex and __index",
     "local log = 0\n"
     "local t = setmetatable({x = 1}, {__newindex = function(t, k, v) log = log + v end, __index = function(t, k) return 5 end})\n"
     "local s = 0\n"
     "for i = 1, 60 do t.x = t.x + 1 t.y = i s = s + t.x + t.y end\n"
     "return s, log, t.x, rawget(t, 'y')",
     TFIN},
    {"a table local assigned in the loop: one from outside it, and one of the loop",
     "local t = {0}\n"
     "local s = 0\n"
     "for i = 1, 200 do\n"
     "  t = {t[1] + i}\n"
     "  local p = {1}\n"
     "  p = {p[1] + i, 2}\n"
     "  s = s + p[1] + #p\n"
     "end\n"
     "return t[1], s",
     TLOK},
    {"tables made in the loop that outlive it, with a callee that makes garbage in between",
     "local function g(x) local u = {x, x, x} return u[1] + #u end\n"
     "local keep, s = {}, 0\n"
     "for i = 1, 300 do\n"
     "  local p = {i, i * 2}\n"
     "  local v = g(i)\n"
     "  if i % 50 == 0 then keep[#keep + 1] = p end\n"
     "  s = s + p[2] + v\n"
     "end\n"
     "return s, #keep, keep[1][1], keep[6][2]",
     TLGROW},  // (the store in the branch has not run when the loop is compiled: the code leaves there once, which is no bailout)
    {"a table of tables: the elements of an element stored and read without a local",
     "local g = {}\n"
     "for i = 1, 20 do g[i] = {} end\n"
     "for i = 1, 20 do for j = 1, 20 do g[i][j] = i * j end end\n"
     "local u = 0\n"
     "for i = 1, 20 do u = u + g[i][i] + #g[i] end\n"
     "return u, g[20][20], #g[7]",
     TLGROW},
    {"an element of an element read into a local in an inner loop: the outer loop is refused, the inner one compiled at each entry",
     "local g = {}\n"
     "for i = 1, 20 do g[i] = {} end\n"
     "for i = 1, 20 do for j = 1, 20 do g[i][j] = i * j end end\n"
     "local s = 0\n"
     "for i = 1, 20 do for j = 1, 20 do s = s + g[i][j] end end\n"
     "return s",
     TREF},
    {"records in an array: fields read and written through a local and without one",
     "local ps = {}\n"
     "for i = 1, 100 do ps[i] = {x = i * 1.0, v = 0.5, n = 0} end\n"
     "for i = 1, 100 do local p = ps[i] p.x = p.x + p.v * 2 p.n = p.n + 1 end\n"
     "for i = 1, 100 do local p = ps[i] p.x = p.x + p.v * 2 p.n = p.n + 1 end\n"
     "local s, n = 0.0, 0\n"
     "for i = 1, 100 do s = s + ps[i].x n = n + ps[i].n ps[i].v = 0.25 end\n"
     "return s, n, ps[100].v",
     TLGROW},
    {"an element that is not a table where the others are: the interpreter raises its error",
     "local ps = {{1}, {2}, 3, {4}}\n"
     "local function f() local s = 0 for i = 1, 4 do local p = ps[i] s = s + p[1] end return s end\n"
     "local function h() local ps2 = {{1}, {2}, 3, {4}} local s = 0 for i = 1, 4 do local p = ps2[i] s = s + p[1] end return s end\n"
     "local ok, err = pcall(h)\n"
     "return ok, err",
     TFIN},
    {"a branch that is not taken until late: the code leaves at it once, and another version has it compiled",
     "local ps = {}\n"
     "for i = 1, 300 do ps[i] = {x = i, z = 0} end\n"
     "local s = 0\n"
     "for i = 1, 300 do local p = ps[i] if i > 250 then p.z = i s = s + p.z end s = s + p.x end\n"
     "return s, ps[251].z, ps[250].z",
     TCOLD},
    {"a slot that a table and a number share in two branches",
     "local s = 0\n"
     "for i = 1, 200 do\n"
     "  if i % 2 == 0 then local t = {i, 1} s = s + t[1] + t[2] else local n = i * 2 s = s + n end\n"
     "  if i % 3 == 0 then local m = 0.5 s = s + 1 else local u = {5} s = s + u[1] end\n"
     "end\n"
     "return s",
     TLOK},
    {"a table whose elements change kind: integers, then a float, then a table",
     "local t = {1, 2, 3}\n"
     "local function sum(t) local r = 0 for i = 1, 3 do local p = {t[i], i} r = r + p[1] + p[2] end return r end\n"
     "local a = sum(t) t[2] = 0.5\n"
     "local ok, b = pcall(sum, t) t[2] = {7}\n"
     "local ok2, c = pcall(sum, t)\n"
     "return a, ok, b, ok2, c",
     TFIN},
    {"a hole read in a comparison: the interpreter raises the error from the statement",
     "local a = {}\n"
     "for i = 1, 5 do a[i] = i end\n"
     "a[3] = nil\n"
     "local c = 0\n"
     "for i = 1, 5 do if a[i] < 4 then c = c + 1 end end\n"
     "return c",
     TDEOPT},
    {"a table written in a loop: each store grows the array (the code's helper, no deopt), and the length after the loop",
     "local t = {}\n"
     "for i = 1, 10 do t[i] = i end\n"
     "return #t",
     TGROW},
    // Appends and stores outside the array part (docs/notes/ast.md, "Allocation and safe points"): the interpreter's own store,
    // called by the code. The length of a table is the interpreter's border.
    {"appends at #t + 1, of integers and of floats, and the lengths in the loop",
     "local a, b, s = {}, {}, 0\n"
     "for i = 1, 300 do a[#a + 1] = i * 3 b[#b + 1] = i / 4 if #a ~= i then s = s + 1 end end\n"
     "for i = 1, 300 do if a[i] ~= i * 3 then s = s + 1 end if b[i] ~= i / 4 then s = s + 1 end end\n"
     "return s, #a, #b, a[300], b[300]",
     TGROW},
    {"a length in the condition of a while loop that appends",
     "local t = {}\n"
     "while #t < 200 do t[#t + 1] = #t * 2 end\n"
     "local s = 0\n"
     "for i = 1, #t do if t[i] == (i - 1) * 2 then s = s + 1 end end\n"
     "return s, #t",
     TGROW},
    {"a nil stored one past the end is no store; the keys after the hole wait in the hash part",
     "local t, c = {}, 0\n"
     "for i = 1, 60 do t[i] = nil if i % 7 ~= 0 then t[i] = i end end\n"
     "for i = 1, 60 do if t[i] then c = c + 1 end end\n"
     "return c, #t, t[6], t[7], t[8], t[60]",
     TGROWD},
    {"keys stored ahead of the array part, then the gaps filled: the waiting keys move over",
     "local t, s = {}, 0\n"
     "for i = 1, 50 do t[i * 2] = i end\n"
     "for i = 1, 100, 2 do t[i] = -i end\n"
     "for i = 1, 100 do s = s + t[i] end\n"
     "return s, #t, t[1], t[2], t[99], t[100]",
     TLGROW},
    {"elements of every kind copied onto the end of another table (strings, tables, booleans)",
     "local src = {'a', {7}, true, false, 2.5, 'a long string that is not interned, to be sure of it', 3}\n"
     "local dst = {}\n"
     "for r = 1, 40 do for i = 1, 7 do dst[#dst + 1] = src[i] end end\n"
     "return #dst, dst[1], dst[2][1], dst[3], dst[4], dst[5], dst[272], dst[279][1], dst[280], #dst[6]",
     TGROW},
    {"a table that shrinks: nil stored at #t, and the border of an array part that ends in nils",
     "local t, s = {}, 0\n"
     "for i = 1, 100 do t[i] = i end\n"
     "for i = 1, 60 do t[#t] = nil s = s + #t end\n"
     "return s, #t, t[40], t[41]",
     TLGROW},
    {"a length read into a local and into a sum",
     "local t, s = {}, 0\n"
     "for i = 1, 100 do t[#t + 1] = i local n = #t s = s + n * 2 end\n"
     "return s, #t",
     TLGROW},
    {"the length of a table with __len: the interpreter answers it (in a condition and in a store's key)",
     "local t = setmetatable({}, {__len = function() return 41 end})\n"
     "local u, c = {}, 0\n"
     "for i = 1, 30 do if #t == 41 then c = c + 1 end u[#t - 40 + #u] = i end\n"
     "return c, #u, u[30], rawlen(t)",
     TDEOPT},
    {"the length of a table with __len read into a local: the interpreter finishes those iterations",
     "local t = setmetatable({}, {__len = function() return 2.5 end})\n"
     "local s = 0\n"
     "for i = 1, 30 do local n = #t s = s + n end\n"
     "return s",
     TFIN},
    {"appends in a loop inside the loop, a while and a repeat, with continue",
     "local t, i = {}, 0\n"
     "while i < 40 do\n"
     "  i = i + 1\n"
     "  if i % 4 == 0 then continue end\n"
     "  for j = 1, 3 do t[#t + 1] = i * j end\n"
     "  local k = 0\n"
     "  repeat k = k + 1 t[#t + 1] = k + 0.5 until k >= 2\n"
     "end\n"
     "local s = 0.0\n"
     "for j = 1, #t do s = s + t[j] end\n"
     "return s, #t",
     TLGROW},
    {"appends from a float loop",
     "local t = {}\n"
     "for x = 0.5, 30 do t[#t + 1] = x end\n"
     "return #t, t[1], t[30]",
     TGROW},
    {"a callee that makes garbage, and its result appended",
     "local function mk(i) local x = {i, {i + 1}} return x[2][1] end\n"
     "local t = {}\n"
     "for i = 1, 200 do local v = mk(i) t[#t + 1] = v end\n"
     "local s = 0\n"
     "for i = 1, #t do s = s + t[i] end\n"
     "return s, #t",
     TLGROW},
    {"keys outside the array part (zero and negative) are stored into the hash part",
     "local a = {}\n"
     "for i = 1, 3 do a[i] = true end\n"
     "for i = -1, 2 do a[i] = false end\n"
     "local c = 0\n"
     "for i = -1, 3 do if a[i] then c = c + 1 end end\n"
     "return c",
     TDEOPT},
    {"compound assignment to array elements whose key is a local or a constant (`a[k] += 1` reads and stores the element)",
     "local a = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0}\n"
     "for i = 1, 20000 do local k = i % 10 + 1 a[k] += 1 a[1] -= 1 end\n"
     "return a[1], a[2], a[10]",
     TOK},
    // The hidden slots of the 3.0 syntax (docs/notes/luajit.md, "The tiers"): a compound assignment to a computed key evaluates the
    // key once into a hidden slot, which the code declares like a local and writes back at a deopt (the interpreter's store reads it).
    {"compound assignment to an element whose key is computed: the key is bound to a hidden slot",
     "local a = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0}\n"
     "for i = 1, 2000 do a[i % 10 + 1] += 1 a[(i * 7) % 10 + 1] -= i % 3 end\n"
     "return a[1], a[2], a[10]",
     TOK},
    {"a computed key outside the array part: the store is the interpreter's, with the key the code bound",
     "local a = {0, 0, 0, 0}\n"
     "for i = 1, 400 do a[i % 6 + 1] = (a[i % 6 + 1] ?? 0) + 1 a[i % 6 + 1] += i end\n"
     "return a[1], a[4], a[5], a[6]",
     TDEOPT},
    {"a compound assignment whose key is a call: the call is made once",
     "local calls = 0\n"
     "local function key(i) calls = calls + 1 return i % 4 + 1 end\n"
     "local a = {0, 0, 0, 0}\n"
     "local function run() for i = 1, 400 do a[key(i)] += 2 end end\n"
     "run()\n"
     "return a[1], a[2], a[3], a[4], calls",
     TREF},  // (the table is an upvalue of run: not a local of the loop)
    {"a compound assignment whose key is a call, on a local table",
     "local calls = 0\n"
     "local function key(i) calls = calls + 1 return i % 4 + 1 end\n"
     "local a = {0, 0, 0, 0}\n"
     "for i = 1, 400 do a[key(i)] += 2 end\n"
     "return a[1], a[2], a[3], a[4], calls",
     TOK},
    // `x ?? y`: a number is never nil, so y is not evaluated; a nil table element gives y (a table with a metatable is left to the
    // interpreter, whose __index may answer).
    {"`??` on numbers and on table elements with holes",
     "local a, n, m, s = {}, 0, 0.0, 0\n"
     "for i = 1, 100 do a[i] = i end\n"
     "for i = 7, 100, 7 do a[i] = nil end\n"
     "for i = 1, 100 do\n"
     "  if (a[i] ?? 0) > 50 then n = n + 1 end\n"
     "  if (a[i] ?? -1) < 0 then m = m + 0.5 end\n"
     "  s = s + (i ?? 1000) + ((i * 2) ?? n)\n"
     "end\n"
     "return n, m, s",
     TOK},
    {"`??` of float elements, and of keys outside the array part (a deopt)",
     "local f, c1, c2 = {}, 0, 0\n"
     "for i = 1, 60 do f[i] = i * 0.25 end\n"
     "f[30] = nil\n"
     "for i = 0, 70 do\n"
     "  if (f[i] ?? 100.5) > 99.0 then c1 = c1 + 1 end\n"
     "  if (f[i] ?? 7.5) == 7.5 then c2 = c2 + 1 end\n"
     "end\n"
     "return c1, c2",
     TDEOPT},
    {"`??` of an element of a table with __index, read into a local: the interpreter answers the nil",
     "local d = setmetatable({1, nil, 3, nil, 5, nil, 7, nil, 9, nil, 11, nil, 13, 14}, {__index = function(t, k) return k * 2 end})\n"
     "local c = 0\n"
     "for i = 1, 20 do if (d[i] ?? 1000) < 1000 then c = c + (d[i] ?? 1000) end end\n"
     "return c",
     TFIN},
    {"`??` of an element of a table with __index, in conditions only",
     "local d = setmetatable({1, nil, 3, nil, 5, nil, 7, nil, 9, nil, 11, nil, 13, 14}, {__index = function(t, k) return k * 2 end})\n"
     "local c = 0\n"
     "for i = 1, 20 do if (d[i] ?? 1000) < 1000 then c = c + 1 end if (d[i] ?? 0) == i then c = c + 100 end end\n"
     "return c",
     TDEOPT},
    {"`??` whose two values are of different kinds (the array's first element is an integer) is refused",
     "local a, c = {1, 2, 3}, 0\n"
     "for i = 1, 300 do if (a[i % 4 + 1] ?? 0.5) > 1 then c = c + 1 end end\n"
     "return c",
     TREF},
    // Reads of a named vararg (`...name`, whose table is never built): `name.n` is the frame's count, `name[k]` an extra argument of
    // the frame, read like an element (its kind is checked; past the end it is nil).
    {"a named vararg: its count, its values in comparisons, their truth",
     "local function sum(n, ...args)\n"
     "  local s, big = 0, 0\n"
     "  for i = 1, n do\n"
     "    if args[i % args.n + 1] > 2 then big = big + 1 end\n"
     "    if args[i] then s = s + 1 end\n"
     "    if args[1] > args[2] then s = s + args.n end\n"
     "    if not args[i % 9] then s = s + 1000 end\n"
     "  end\n"
     "  return s, big\n"
     "end\n"
     "local a, b = sum(3000, 1, 5, 2, 7, 3)\n"
     "local c, d = sum(3000, 5.5, 0.5, 2.5)\n"
     "local e, f = sum(300, 9, 1, 4)\n"
     "return a, b, c, d, e, f",
     TOK},
    {"a named vararg of another kind than the code reads it as: the interpreter's comparison, and its error",
     "local function sum(n, ...args)\n"
     "  local big = 0\n"
     "  for i = 1, n do if args[i % args.n + 1] > 2 then big = big + 1 end end\n"
     "  return big\n"
     "end\n"
     "local a = sum(300, 1, 5, 2.5, 7)\n"
     "local ok, err = pcall(sum, 300, 1, 5, 'x')\n"
     "local ok2, err2 = pcall(sum, 300, 1, nil, 3)\n"
     "return a, ok, err, ok2, err2",
     TDEOPT},
    {"`??` of a named vararg: past the end and nil give the other value",
     "local function pick(n, ...v)\n"
     "  local c, d = 0, 0.0\n"
     "  for i = 1, n do\n"
     "    if (v[i % 5 + 1] ?? 0) > 1 then c = c + 1 end\n"
     "    if (v[i] ?? 7) == 7 then d = d + 0.5 end\n"
     "    if v[2] ~= v[1] then c = c + v.n end\n"
     "  end\n"
     "  return c, d\n"
     "end\n"
     "local a, b = pick(2000, 1, 2, 3)\n"
     "local c, d = pick(2000, 4.5, 0.5)\n"
     "local e, f = pick(2000, 4, nil, 6)\n"
     "return a, b, c, d, e, f, pick(100)",
     TOK},
};

// The table cases: each agrees with the interpreter, and its counters say what the JIT did (see TabExpect).
// STRESS: every safe point collects (State::gc_stress), in the interpreter and in the code, whose loops then all have safe points.
static void table_cases_section(bool avail, bool stress = false) {
  unsigned long long safepoints = 0;
  for (const TabCase& c : tab_cases) {
    State P;
    P.open_libs();
    if (stress) P.gc_stress = true;
    TierOptions off;
    off.mode = TierOptions::Off;
    P.enable_tier(off);
    std::string want = eval(P, c.code);
    State S;
    S.open_libs();
    if (stress) S.gc_stress = true;
    jit_on_tables(S);
    std::string got = eval(S, c.code);
    const nfcast::Stats& st = S.stats;
    bool same = got == want;
    CHECK(same);
    if (!same) std::printf("  %s: got %s, want %s\n", c.name, got.c_str(), want.c_str());
    if (!avail) {
      CHECK(st.jit_compiled == 0 && st.jit_entries == 0 && st.jit_refused >= 1);
    } else {
      TabExpect w = c.want;
      if (nfcast::jit::count::enabled() && (w == TFIN || w == TLOK || w == TLDEOPT || w == TLGROW || w == TCOLD)) w = TREF;
      if (nfcast::jit::count::enabled() && (w == TGROW || w == TGROWD)) w = TDEOPT;
      if (nfcast::jit::count::enabled()) {  // (a count run's code has no safe points)
        CHECK(st.jit_safepoints == 0);
      } else if (S.gc_stress) {  // the same loops with a collection at every loop edge: the code leaves for each and goes on (Stats::jit_safepoints)
        CHECK(st.jit_safepoints >= 1 || st.jit_entries == 0);
        safepoints += st.jit_safepoints;
      } else {
        CHECK(st.jit_safepoints == 0);
      }
      switch (w) {
        case TGROW: case TLGROW:
          CHECK(st.jit_compiled >= 1 && st.jit_entries >= 1 && st.jit_refused == 0 && st.jit_bailouts == st.jit_guard_misses && st.jit_grows >= 1);
          break;
        case TGROWD:
          CHECK(st.jit_compiled >= 1 && st.jit_entries >= 1 && st.jit_refused == 0 && st.jit_bailouts > st.jit_guard_misses && st.jit_grows >= 1);
          break;
        case TOK: case TLOK: CHECK(st.jit_compiled >= 1 && st.jit_entries >= 1 && st.jit_refused == 0); break;
        case TDEOPT: case TLDEOPT:
          CHECK(st.jit_compiled >= 1 && st.jit_entries >= 1 && st.jit_refused == 0 && st.jit_bailouts > st.jit_guard_misses);
          break;
        case TREF: CHECK(st.jit_refused >= 1); break;
        case TCOLD: CHECK(st.jit_compiled >= 1 && st.jit_refused == 0 && st.jit_bailouts == st.jit_guard_misses); break;
        case TFIN: CHECK(st.jit_compiled >= 1 && st.jit_refused == 0 && st.jit_bailouts > st.jit_guard_misses); break;
      }
    }
    std::printf("%s  %-70.70s %s  (compiled %llu, entries %llu, refused %llu, bailouts %llu)\n", same ? "ok  " : "FAIL", c.name,
                got.size() > 60 ? (got.substr(0, 57) + "...").c_str() : got.c_str(), static_cast<unsigned long long>(st.jit_compiled),
                static_cast<unsigned long long>(st.jit_entries), static_cast<unsigned long long>(st.jit_refused),
                static_cast<unsigned long long>(st.jit_bailouts));
  }
  if (stress) std::printf("ok   the table cases with a collection at every safe point: %llu safe points taken from the code\n", safepoints);
}

// The versions of a loop's code (docs/notes/ast.md, "Versions"): a function whose loop is run on other kinds of locals or of
// elements than the ones its code was made for gets another version, up to four; each program agrees with the interpreter, and the
// counters say how many versions were made, and whether an entry was left to the interpreter.
static void versions_section(bool avail) {
  struct VCase {
    const char* name;
    const char* code;
    unsigned versions;   // Stats::jit_versions
    bool clean;          // no guard miss and no bailout
  };
  static const VCase cases[] = {
      {"a maximum over an array of integers, then of floats, in turn",
       "local ai, af = {}, {}\n"
       "for i = 1, 300 do ai[i] = (i * 37) % 101 af[i] = i * 0.25 end\n"
       "local function maxof(t, n) local own = {} local m = t[1] for i = 2, n do local x = t[i] if x > m then m = x end end return m end\n"
       "local s = 0\n"
       "for r = 1, 6 do s = s + maxof(ai, 300) + maxof(af, 300) end\n"
       "return s",
       1, true},
      {"a dot product of the four pairs of an integer and a float array",
       "local ai, af = {}, {}\n"
       "for i = 1, 200 do ai[i] = i % 13 af[i] = i * 0.5 end\n"
       "local function dot(a, b, n) local own = {} local s = 0.0 for i = 1, n do s = s + a[i] * b[i] end return s end\n"
       "local t = 0.0\n"
       "for r = 1, 5 do t = t + dot(af, af, 200) + dot(ai, af, 200) + dot(ai, ai, 200) + dot(af, ai, 200) end\n"
       "return t",
       3, true},
      {"eight kinds of entry: four versions, and the rest run a version that deopts or the interpreter",
       "local ai, af = {}, {}\n"
       "for i = 1, 60 do ai[i] = i af[i] = i + 0.5 end\n"
       "local function mix(a, b, c)\n"
       "  local own, s, n = {}, 0.0, 0\n"
       "  for i = 1, 60 do local x, y, z = a[i], b[i], c[i] if x < y then n = n + 1 end s = s + x + y * 2 + z * 3 end\n"
       "  return s + n\n"
       "end\n"
       "local t = 0.0\n"
       "for r = 1, 3 do\n"
       "  t = t + mix(ai, ai, ai) + mix(af, ai, ai) + mix(ai, af, ai) + mix(af, af, ai)\n"
       "  t = t + mix(ai, ai, af) + mix(af, ai, af) + mix(ai, af, af) + mix(af, af, af)\n"
       "end\n"
       "return t",
       3, false},
      {"a loop that is refused for the other kind (its integer sum would take a float): the interpreter runs those calls",
       "local function acc(x) local own = {} local s = 0 for i = 1, 100 do s = s + x end return s end\n"
       "local t = 0\n"
       "for r = 1, 5 do t = t + acc(r) + acc(r + 0.5) end\n"
       "return t",
       0, false},
      {"a table local that is a number on a later call: no version, the interpreter raises its error",
       "local function first(t, n) local own = {} local s = 0 for i = 1, n do if t[i] > 0 then s = s + 1 end end return s end\n"
       "local a = first({1, 2, 3}, 3)\n"
       "local ok, e = pcall(first, 7, 3)\n"
       "return a, ok, e, first({1, -2, 3}, 3)",
       0, false},
      {"named varargs of integers, then of floats",
       "local function sum(n, ...args) local s = 0 for i = 1, n do local v = args[i] if v > 1 then s = s + 1 end end return s end\n"
       "local t = 0\n"
       "for r = 1, 4 do t = t + sum(3, 1, 2, 3) + sum(3, 0.5, 1.5, 2.5) end\n"
       "return t",
       1, true},
  };
  for (int stress = 0; stress < 2; ++stress) {
    for (const VCase& c : cases) {
      State P;
      P.open_libs();
      if (stress) P.gc_stress = true;
      TierOptions off;
      off.mode = TierOptions::Off;
      P.enable_tier(off);
      std::string want = eval(P, c.code);
      State S;
      S.open_libs();
      if (stress) S.gc_stress = true;
      jit_on_tables(S);
      std::string got = eval(S, c.code);
      const nfcast::Stats& st = S.stats;
      bool same = got == want;
      CHECK(same);
      if (!same) std::printf("  %s: got %s, want %s\n", c.name, got.c_str(), want.c_str());
      if (avail && !nfcast::jit::count::enabled()) {
        CHECK(st.jit_versions == c.versions);
        if (c.clean) CHECK(st.jit_guard_misses == 0 && st.jit_bailouts == 0);
        else CHECK(st.jit_bailouts >= 1);
      } else {
        CHECK(st.jit_versions == 0);
      }
      std::printf("%s  %-70.70s %s  (compiled %llu, versions %llu, entries %llu, guard misses %llu, bailouts %llu%s)\n", same ? "ok  " : "FAIL",
                  c.name, got.size() > 60 ? (got.substr(0, 57) + "...").c_str() : got.c_str(), static_cast<unsigned long long>(st.jit_compiled),
                  static_cast<unsigned long long>(st.jit_versions), static_cast<unsigned long long>(st.jit_entries),
                  static_cast<unsigned long long>(st.jit_guard_misses), static_cast<unsigned long long>(st.jit_bailouts),
                  stress ? ", a collection at every safe point" : "");
    }
  }
}

// The memory limit (State::memory_limit) in loops that append: "not enough memory" is raised at the safe point of the same loop
// edge as in the interpreter (the code tests for it where the interpreter's loop_edge is), or by the same allocation, so the
// tables are as long, and the locals what they are, when pcall returns. No loop is left for a deopt on the way.
static void memory_limit_section(bool avail) {
  static const char* const progs[] = {
      "local function fill(t) for i = 1, 100000000 do t[i] = i end end\n"
      "local t = {}\n"
      "local ok, e = pcall(fill, t)\n"
      "return ok, e, #t",
      "local function fill(t, u)\n"
      "  local n = 0\n"
      "  while true do\n"
      "    n = n + 1\n"
      "    for j = 1, 3 do u[#u + 1] = j * 0.5 end\n"
      "    t[#t + 1] = n\n"
      "  end\n"
      "end\n"
      "local t, u = {}, {}\n"
      "local ok, e = pcall(fill, t, u)\n"
      "return ok, e, #t, #u",
      "local function fill(t) local i = 0 repeat i = i + 1 t[i * 2] = i t[1] = i until i < 0 end\n"
      "local t = {0}\n"
      "local ok, e = pcall(fill, t)\n"
      "return ok, e, t[1]",
      "local function fill(t) for i = 1, 100000000 do t[i] = {i, x = 0.5} end end\n"
      "local t = {}\n"
      "local ok, e = pcall(fill, t)\n"
      "return ok, e, #t, t[#t][1]",
      "local function fill(t) local n = 0 while true do n = n + 1 local p = {n, n} local q = {} q[1] = n t[#t + 1] = p t.n = q[1] end end\n"
      "local t = {}\n"
      "local ok, e = pcall(fill, t)\n"
      "return ok, e, #t, t.n, t[#t][2]",
  };
  for (const char* code : progs) {
    State P;
    P.open_libs();
    P.memory_limit = 3u << 20;
    TierOptions off;
    off.mode = TierOptions::Off;
    P.enable_tier(off);
    std::string want = eval(P, code);
    State S;
    S.open_libs();
    S.memory_limit = 3u << 20;
    jit_on_tables(S);
    std::string got = eval(S, code);
    // A count run's code has no safe points and leaves each append to the interpreter, which meets no loop edge there: the limit
    // is then found by the allocation that passes half as much again (State::check_limit), later than in the interpreter.
    bool same = (got == want || nfcast::jit::count::enabled()) && want.find("not enough memory") != std::string::npos &&
                got.find("not enough memory") != std::string::npos;
    CHECK(same);
    if (!same) std::printf("  memory limit: got %s, want %s\n", got.c_str(), want.c_str());
    if (avail && !nfcast::jit::count::enabled()) CHECK(S.stats.jit_compiled >= 1 && S.stats.jit_grows >= 1 && S.stats.jit_bailouts == 0 && S.stats.jit_safepoints >= 1);
    std::printf("%s  the memory limit in a loop that appends: %s  (grows %llu, safe points %llu, collections %llu)\n", same ? "ok  " : "FAIL",
                got.c_str(), static_cast<unsigned long long>(S.stats.jit_grows), static_cast<unsigned long long>(S.stats.jit_safepoints),
                static_cast<unsigned long long>(S.stats.gc_cycles));
  }
}

// The generated table programs: a table a of integers, floats and booleans (filled by a loop, with a hole in some), and a loop over
// statements that read its elements in conditions and write them, at keys that run past it (0 and the keys beyond the end among them),
// with copies of elements and arithmetic on them. Each program must agree with the interpreter, JIT on or off, whether its loop is
// compiled, refused, or deopts (a comparison of a hole is an error both raise).
static std::string gen_tkey(Rng& r) {
  static const char* ks[] = {"k", "k + 1", "k - 1", "k * 2", "7 - k", "(k * 3) % 11", "0", "k + 5"};
  return ks[r.pick(8)];
}
static std::string gen_tval(Rng& r) {
  switch (r.pick(6)) {
    case 0: return "true";
    case 1: return "false";
    case 2: return std::to_string(r.pick(9) - 4);
    case 3: return "k * 0.5";
    case 4: return "a[" + gen_tkey(r) + "]";
    default: return "nil";
  }
}
static std::string gen_tcond(Rng& r) {
  switch (r.pick(4)) {
    case 0: return "a[" + gen_tkey(r) + "]";
    case 1: return "a[" + gen_tkey(r) + "] < " + std::to_string(r.pick(10) - 3);
    case 2: return "a[" + gen_tkey(r) + "] == " + std::to_string(r.pick(4));
    default: return "a[" + gen_tkey(r) + "] < " + std::to_string(r.pick(10)) + ".5";
  }
}
// The second batch of table programs (gen_text): a third of the statements use the 3.0 syntax the code lowers, a compound
// assignment to a computed key (its hidden slot), `??` on elements and numbers, and elements read into locals. The first batch is
// generated as before.
static bool gen_text = false;
static std::string gen_xstmt(Rng& r) {
  static const char* ops[] = {"+=", "-=", "*=", "|=", "//="};
  std::string k = gen_tkey(r);
  switch (r.pick(9)) {
    case 6: return "c = c + a[" + k + "]\n";  // an element read into a local (an element that is not a number is the interpreter's error)
    case 7: return "do local x = a[" + k + "] if x > " + std::to_string(r.pick(6)) + " then c = c + 1 end end\n";
    case 8: return "do local y = (a[" + k + "] ?? 1) + a[" + gen_tkey(r) + "] c = c + y * 2 end\n";
    case 0: return "a[" + k + "] " + ops[r.pick(5)] + " " + std::to_string(1 + r.pick(4)) + "\n";
    case 1: return "a[" + k + "] += a[" + gen_tkey(r) + "] ?? " + std::to_string(r.pick(3)) + "\n";
    case 2: return "if (a[" + k + "] ?? " + std::to_string(r.pick(6)) + ") < " + std::to_string(r.pick(8)) + " then c = c + 1 end\n";
    case 3: return "a[" + k + "] = (a[" + k + "] ?? 0) + 1\n";
    case 4: return "if (a[" + k + "] ?? 2.5) > " + std::to_string(r.pick(5)) + ".25 then c = c + 2 end\n";
    default: return "c = c + (k ?? 100) + ((c * 2) ?? k)\n";
  }
}
static std::string gen_tstmt(Rng& r, int depth) {
  if (gen_text && r.pick(3) == 0) return gen_xstmt(r);
  switch (r.pick(depth > 0 ? 5 : 3)) {
    case 0: return "a[" + gen_tkey(r) + "] = " + gen_tval(r) + "\n";
    case 1: return "if " + gen_tcond(r) + " then c = c + 1 end\n";
    case 2: return "c = c + " + std::to_string(r.pick(5)) + "\n";
    case 3: return "if " + gen_tcond(r) + " then\n" + gen_tstmt(r, depth - 1) + "else\n" + gen_tstmt(r, depth - 1) + "end\n";
    default: return "a[" + gen_tkey(r) + "] = a[" + gen_tkey(r) + "] + 1\n";
  }
}
static std::string gen_table_program(Rng& r) {
  int n = 4 + r.pick(8);
  std::string fill = "local a = {}\n";
  fill += "for i = 1, " + std::to_string(n) + " do\n";
  fill += r.pick(2) ? "  if i % 3 == 0 then a[i] = true else a[i] = i end\n" : "  if i % 3 == 0 then a[i] = i * 0.5 else a[i] = i end\n";
  fill += "end\n";
  if (r.pick(2)) fill += "a[" + std::to_string(1 + r.pick(n)) + "] = nil\n";
  if (r.pick(2)) fill += "a[" + std::to_string(n + 2) + "] = true\n";
  std::string body;
  int count = 2 + r.pick(3);
  for (int k = 0; k < count; ++k) body += gen_tstmt(r, 2);
  std::string loop = "local c = 0\nfor k = 0, " + std::to_string(n + 3) + " do\n" + body + "end\n";
  if (r.pick(2)) loop = "local c = 0\nlocal k = 1\nwhile k <= " + std::to_string(n) + " do\n" + body + "k = k + 1\nend\n";
  return fill + loop + "return c, a[1], a[2]";
}

static void generated_table_section(bool avail, bool ext = false, bool stress = false) {
  const int kPrograms = 300;
  Rng r{ext ? 0x5BE0CD19137E2179ULL : 0x3C6EF372FE94F82BULL};
  gen_text = ext;
  unsigned long long compiled = 0, entries = 0, refused = 0, bailouts = 0, grows = 0, safepoints = 0;
  int fails = 0;
  for (int k = 0; k < kPrograms; ++k) {
    std::string code = gen_table_program(r);
    State P;
    P.open_libs();
    if (stress) P.gc_stress = true;
    TierOptions off;
    off.mode = TierOptions::Off;
    P.enable_tier(off);
    std::string want = eval(P, code);
    State S;
    S.open_libs();
    if (stress) S.gc_stress = true;
    jit_on_tables(S);
    std::string got = eval(S, code);
    compiled += S.stats.jit_compiled;
    entries += S.stats.jit_entries;
    refused += S.stats.jit_refused;
    bailouts += S.stats.jit_bailouts;
    grows += S.stats.jit_grows;
    safepoints += S.stats.jit_safepoints;
    if (got != want) {
      ++fails;
      std::printf("FAIL generated table program %d:\n%s\n  got %s\n  want %s\n", k, code.c_str(), got.c_str(), want.c_str());
    }
  }
  CHECK(fails == 0);
  if (avail) CHECK(compiled >= 1 && entries >= 1);
  gen_text = false;
  if (avail && stress && !nfcast::jit::count::enabled()) CHECK(safepoints >= 1);
  if (avail && !stress && !std::getenv("NFCAST_GC_STRESS")) CHECK(safepoints == 0);
  std::printf("%s %d generated table programs%s%s: %llu loops compiled, %llu takeovers, %llu refused, %llu bailouts, %llu stores by the helper, %llu safe points%s\n",
              fails ? "FAIL" : "ok  ", kPrograms, ext ? " with the 3.0 syntax" : "", stress ? ", a collection at every safe point" : "", compiled,
              entries, refused, bailouts, grows, safepoints, fails ? " (FAILURES)" : "");
}


// ---- the math library functions as operations (docs/notes/ast.md, "Native calls" and "JIT") ----------------------------------------
// floor, ceil, min, max, fmod, abs, sqrt, tointeger and the libm functions, called as fields bound at load (BIND), as fields read at
// every call (WARM: the field nodes specialize at their first evaluation, so the loop compiled at its first edge has them), or
// through locals, upvalues and globals that hold them. Each program must give the interpreter's result; the counters say what the
// code did.
struct MathCase {
  const char* name;
  const char* code;
  bool bind;       // State::bind_globals
  Expect expect;   // COMPILED: compiled and entered, none refused; REFUSED: none entered; ANY: only the result
  unsigned long long min_bailouts;  // the code left for the interpreter at least this often (a deopt, or a guard that failed)
};
static const MathCase math_cases[] = {
    {"floor and ceil of integers and floats",
     "local a, b, c = 0, 0, 0\n"
     "for i = -400, 400 do local x = i * 0.37 a = a + math.floor(x) b = b + math.ceil(x) c = c + math.floor(i) - math.ceil(i * 2) end\n"
     "return a, b, c, math.floor(-0.0), math.ceil(-0.5)",
     true, COMPILED, 0},
    {"min and max of integers",
     "local a, b = 0, 0\n"
     "for i = -300, 300 do a = a + math.min(i, 7, -i) + math.max(i % 5, 2) b = b ~ math.max(math.min(i * i, 1000), i, 3) end\n"
     "return a, b, math.min(math.mininteger, math.maxinteger), math.max(math.mininteger, math.maxinteger)",
     true, COMPILED, 0},
    {"min and max of floats keep the first of two that are not ordered",
     "local nan, z = 0.0 / 0.0, 0.0\n"
     "local a, n1, n2, z1, z2, z3, z4 = 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 1.0\n"
     "for i = 1, 300 do\n"
     "  local x = i * 0.25\n"
     "  a = a + math.min(x, 30.5) - math.max(x, 12.25, x * 0.5)\n"
     "  n1 = math.min(nan, x) n2 = math.min(x, nan)\n"
     "  z1 = math.min(z, -z) z2 = math.min(-z, z) z3 = math.max(z, -z) z4 = math.max(-z, z)\n"
     "end\n"
     "return a, n1 ~= n1, n2, 1 / z1, 1 / z2, 1 / z3, 1 / z4, math.max(nan, 1.0) ~= math.max(nan, 1.0), math.max(1.0, nan)",
     true, COMPILED, 0},
    {"fmod, abs, sqrt, tointeger",
     "local a, b, c = 0, 0.0, 0\n"
     "for i = -300, 300 do\n"
     "  a = a + math.fmod(i * 7, 5) + math.fmod(i, -1) + math.fmod(-i, 3) + math.abs(i)\n"
     "  b = b + math.fmod(i * 0.75, 2.5) + math.fmod(i, 0.5) + math.fmod(7.25, i + 0.5) + math.sqrt(math.abs(i * 0.5))\n"
     "  c = c + math.tointeger(i * 2.0) + math.tointeger(i)\n"
     "end\n"
     "return a, b, c, math.fmod(math.mininteger, -1), math.fmod(5, math.mininteger)",
     true, COMPILED, 0},
    {"sin, cos, tan, asin, acos, atan, exp, log",
     "local s, t = 0.0, 0.0\n"
     "for i = 1, 400 do\n"
     "  local x = i * 0.0025\n"
     "  s = s + math.sin(x) * math.cos(i) + math.tan(x) + math.asin(x) - math.acos(x) + math.atan(x) + math.atan(x, i) + math.atan(i, -x)\n"
     "  t = t + math.exp(x) + math.log(x) + math.log(i) + math.exp(-i)\n"
     "end\n"
     "return s, t, math.log(0.0), math.log(-1.0) ~= math.log(-1.0), math.exp(710.0), math.asin(2.0) ~= math.asin(2.0)",
     true, COMPILED, 0},
    {"through locals that hold the functions",
     "local floor, ceil, min, max, fmod, sin = math.floor, math.ceil, math.min, math.max, math.fmod, math.sin\n"
     "local a, b = 0, 0.0\n"
     "for i = 1, 500 do a = a + min(floor(i * 0.3), 90) + max(ceil(i * 0.1), 7) + fmod(i, 9) b = b + sin(i * 0.5) + max(0.25, i * 0.001) end\n"
     "return a, b",
     false, COMPILED, 0},
    {"through upvalues and globals",
     "local floor, max = math.floor, math.max\n"
     "gmin, gsin = math.min, math.sin\n"
     "local function f(n) local a, b = 0, 0.0 for i = 1, n do a = a + gmin(floor(i * 0.3), 90) + max(i % 9, 4) b = b + gsin(i * 0.5) end return a, b end\n"
     "local a, b = f(300)\n"
     "local c, d = f(200)\n"
     "return a, b, c, d",
     false, COMPILED, 0},
    {"as fields of math, read at every call",
     "local a, b = 0, 0.0\n"
     "for i = 1, 500 do a = a + math.min(math.floor(i * 0.3), 90) + math.max(i % 9, 4) b = b + math.sin(i * 0.5) + math.sqrt(i) end\n"
     "return a, b",
     false, COMPILED, 0},
    // A float that floor, ceil and tointeger cannot make an integer of: the code is left at the operation, the interpreter runs the
    // statement (the result is a float, or nil), and the loop is taken over again at the next iteration (no outer local changed kind).
    {"floor of a float beyond the integers",
     "local n1, n2 = 0, 0\n"
     "for i = 1, 310 do\n"
     "  local x = i * 1.5\n"
     "  if i % 100 == 0 then x = x * 1e18 end\n"
     "  local v = math.floor(x) + math.ceil(x)\n"
     "  if v % 2 == 0 then n1 = n1 + 1 else n2 = n2 + 1 end\n"
     "end\n"
     "return n1, n2",
     true, COMPILED, 3},
    {"floor of nan and of the infinities",
     "local nan, inf = 0.0 / 0.0, 1.0 / 0.0\n"
     "local n = 0\n"
     "for i = 1, 60 do\n"
     "  local x = i * 0.5\n"
     "  if i == 20 then x = nan elseif i == 30 then x = inf elseif i == 40 then x = -inf elseif i == 50 then x = -2.0 ^ 63 end\n"
     "  local v = math.floor(x)\n"
     "  if v == v and v > 5 then n = n + 1 end\n"
     "end\n"
     "return n, math.floor(2.0 ^ 62), math.ceil(-2.0 ^ 63), math.floor(2.0 ^ 63)",
     true, ANY, 4},  // (four in one entry of the loop: the interpreter has the rest of it)
    {"tointeger of a float with a fraction is nil",
     "local c1, c2 = 0, 0\n"
     "for i = 1, 300 do\n"
     "  local q = math.tointeger(i / 2)\n"
     "  if q then c1 = c1 + q else c2 = c2 + 1 end\n"
     "end\n"
     "return c1, c2",
     true, ANY, 4},  // every other iteration: after four the interpreter has the rest of the loop
    {"a result that changes the kind of an outer local leaves the loop to the interpreter",
     "local acc, last = 0, 0\n"
     "for i = 1, 300 do\n"
     "  local x = i * 1.5\n"
     "  if i >= 200 then x = x * 1e17 end\n"
     "  last = math.floor(x)\n"
     "  acc = acc + last % 1000\n"
     "end\n"
     "return acc, last",
     true, ANY, 1},
    {"fmod of integers by zero is the interpreter's error",
     "local s = 0\n"
     "for i = 1, 300 do s = s + math.fmod(1000, 150 - i) end\n"
     "return s",
     true, ANY, 1},
    // The binding is checked at every takeover: a local that holds another function makes the guard fail, and the interpreter runs
    // the loop with what the local holds.
    {"a binding that holds another function at the next entry",
     "local calls = 0\n"
     "local function twice(x) calls = calls + 1 return x * 2 end\n"
     "local function run(n, f)\n"
     "  local s = 0\n"
     "  for i = 1, n do s = s + f(i + 0.5) end\n"
     "  return s\n"
     "end\n"
     "return run(300, math.floor), run(300, math.ceil), run(300, twice), run(300, math.floor), calls",
     false, ANY, 2},
    {"a field of math that is replaced",
     "local function run(n) local s = 0 for i = 1, n do s = s + math.floor(i * 0.75) end return s end\n"
     "local a, b = run(300), run(300)\n"
     "local saved = math.floor\n"
     "math.floor = math.ceil\n"
     "local c = run(300)\n"
     "math.floor = function(x) return 2 end\n"
     "local d = run(300)\n"
     "math.floor = saved\n"
     "local realmath = math\n"
     "math = {floor = function(x) return 3 end}\n"
     "local e = run(300)\n"
     "math = realmath\n"
     "return a, b, c, d, e, run(300)",
     false, ANY, 3},
    // The results of min and max are one of their arguments as it is, so an integer and a float there have no static kind; the code
    // has no boolean values (math.ult); a statement that would be run again after a call cannot be left at the operation.
    {"min of an integer and a float is refused",
     "local s = 0.0\nfor i = 1, 300 do s = s + math.min(i, 150.5) end\nreturn s",
     true, REFUSED, 0},
    {"ult is refused",
     "local s = 0\nfor i = 1, 300 do if math.ult(i, 100) then s = s + 1 end end\nreturn s",
     true, REFUSED, 0},
    {"floor of a float after a call in its statement is refused",
     "local function f(x) return x * 0.5 end\n"
     "local s = 0\nfor i = 1, 300 do s = s + f(i) + math.floor(i * 0.3) end\nreturn s",
     true, REFUSED, 0},
    {"a call among the arguments of floor: its kind is the call's to keep",
     "local function f(x) if x == 250 then return 7 end return x * 0.5 end\n"
     "local s = 0\nfor i = 1, 300 do local v = math.max(f(i), 2.5) s = s + math.fmod(v, 2.0) end\nreturn s",
     true, COMPILED, 0},
};

static void math_section(bool avail) {
  std::printf("-- math library functions as operations\n");
  for (const MathCase& c : math_cases) {
    State P;
    P.open_libs();
    P.bind_globals = c.bind;  // (an error names a bound function 'math.fmod', a field 'fmod')
    std::string want = eval(P, c.code);
    State S;
    S.open_libs();
    S.bind_globals = c.bind;
    S.feedback_warm = 1;
    jit_on(S);
    std::string got = eval(S, c.code);
    const nfcast::Stats& st = S.stats;
    bool ok = got == want;
    // (in a count run the field `math.floor` and a global are not callees the code takes: only the result is checked there)
    bool counted_field = nfcast::jit::count::enabled() && ((!c.bind && std::strstr(c.code, "math.floor(") != nullptr) || std::strstr(c.code, "gmin") != nullptr);
    if (avail && c.expect == COMPILED && !counted_field) ok = ok && st.jit_compiled >= 1 && st.jit_entries >= 1 && st.jit_refused == 0;
    if (avail && c.expect == REFUSED) ok = ok && st.jit_refused >= 1 && st.jit_entries == 0;
    if (avail && !counted_field) ok = ok && st.jit_bailouts >= c.min_bailouts;
    CHECK(ok);
    std::printf("%s math: %s: %s  (compiled %llu, entered %llu, refused %llu, bailouts %llu, guard misses %llu)\n", ok ? "ok  " : "FAIL",
                c.name, got.c_str(), (unsigned long long)st.jit_compiled, (unsigned long long)st.jit_entries,
                (unsigned long long)st.jit_refused, (unsigned long long)st.jit_bailouts, (unsigned long long)st.jit_guard_misses);
    if (got != want) std::printf("  want %s\n", want.c_str());
  }
  // The depth limit: a math function is a native call in the interpreter, which raises a stack overflow when the function that
  // makes it runs at State::max_depth. The code is not entered there, so the error is the interpreter's.
  {
    const char* code =
        "local floor = math.floor\n"
        "local function deep(n)\n"
        "  if n > 0 then return deep(n - 1) + 0 end\n"
        "  local s = 0\n"
        "  for i = 1, 50 do s = s + floor(i * 0.5) end\n"
        "  return s\n"
        "end\n"
        "local r = ''\n"
        "for k = 90, 100 do local ok, v = pcall(deep, k) r = r .. (ok and 'y' or 'n') end\n"
        "return r";
    State P;
    P.open_libs();
    P.max_depth = 100;
    std::string want = eval(P, code);
    State S;
    S.open_libs();
    S.max_depth = 100;
    jit_on(S);
    std::string got = eval(S, code);
    CHECK(got == want);
    CHECK(want.find('y') != std::string::npos && want.find('n') != std::string::npos);
    if (avail) CHECK(S.stats.jit_entries >= 1 && S.stats.jit_guard_misses >= 1);
    std::printf("ok   math: at the depth limit: %s (want %s)\n", got.c_str(), want.c_str());
  }
}

// Generated loops with the math functions: integer and float statements as in the mixed batch, with the functions on operands of
// both kinds, on nan, the infinities and floats beyond the integers. Each must give the interpreter's result (with the sign of a nan
// dropped); not every loop compiles (an integer and a float in min or max, an integer local that would take a float).
static int math_mode = 0;  // how the functions are named: 0 fields bound at load, 1 locals, 2 fields read at every call
static std::string mfn(const char* name) { return math_mode == 1 ? std::string(name) : std::string("math.") + name; }
static std::string gen_qflt(Rng& r, int depth);
static std::string gen_qint(Rng& r, int depth) {
  static const char* leaves[] = {"a", "b", "i"};
  if (depth <= 0 || r.pick(4) == 0) {
    switch (r.pick(3)) {
      case 0: return leaves[r.pick(3)];
      case 1: return std::to_string(r.pick(20) - 10);
      default: return leaves[r.pick(3)];
    }
  }
  switch (r.pick(10)) {
    case 0: {
      std::string l = gen_qint(r, depth - 1);
      static const char* ops[] = {" + ", " - ", " * "};
      std::string op = ops[r.pick(3)];
      return "(" + l + op + gen_qint(r, depth - 1) + ")";
    }
    case 1: return mfn(r.pick(2) ? "floor" : "ceil") + "(" + gen_qflt(r, depth - 1) + " * 0.125)";
    case 2: return mfn(r.pick(2) ? "floor" : "ceil") + "(" + gen_qint(r, depth - 1) + ")";
    case 3:
    case 4: {
      std::string l = gen_qint(r, depth - 1);
      std::string f = mfn(r.pick(2) ? "min" : "max");
      if (r.pick(3) == 0) return f + "(" + l + ", " + gen_qint(r, depth - 1) + ", " + gen_qint(r, depth - 1) + ")";
      return f + "(" + l + ", " + gen_qint(r, depth - 1) + ")";
    }
    case 5: return mfn("abs") + "(" + gen_qint(r, depth - 1) + ")";
    case 6: {
      std::string l = gen_qint(r, depth - 1);
      static const char* divs[] = {"3", "-4", "-1", "7", "1"};
      return mfn("fmod") + "(" + l + ", " + divs[r.pick(5)] + ")";
    }
    case 7: return mfn("tointeger") + "(" + gen_qint(r, depth - 1) + ")";
    case 8: return mfn("tointeger") + "(" + gen_qint(r, depth - 1) + " * 2.0)";
    default: return "(" + gen_qint(r, depth - 1) + " % 1000)";
  }
}
static std::string gen_qflt(Rng& r, int depth) {
  static const char* leaves[] = {"x", "y", "0.5", "-2.25", "3.0", "-0.0", "0.0", "7.75", "1e300", "nan", "inf"};
  if (depth <= 0 || r.pick(4) == 0) return leaves[r.pick(r.pick(4) ? 8 : 11)];
  switch (r.pick(10)) {
    case 0: {
      std::string l = gen_qflt(r, depth - 1);
      static const char* ops[] = {" + ", " - ", " * ", " / "};
      std::string op = ops[r.pick(4)];
      return "(" + l + op + gen_qflt(r, depth - 1) + ")";
    }
    case 1:
    case 2: {
      std::string l = gen_qflt(r, depth - 1);
      std::string f = mfn(r.pick(2) ? "min" : "max");
      if (r.pick(3) == 0) return f + "(" + l + ", " + gen_qflt(r, depth - 1) + ", " + gen_qflt(r, depth - 1) + ")";
      return f + "(" + l + ", " + gen_qflt(r, depth - 1) + ")";
    }
    case 3: return mfn("abs") + "(" + gen_qflt(r, depth - 1) + ")";
    case 4: {
      std::string l = r.pick(3) ? gen_qflt(r, depth - 1) : gen_qint(r, depth - 1);
      return mfn("fmod") + "(" + l + ", " + (r.pick(3) ? gen_qflt(r, depth - 1) : gen_qint(r, depth - 1) + " + 0.5") + ")";
    }
    case 5: return mfn("sqrt") + "(" + (r.pick(2) ? gen_qflt(r, depth - 1) : gen_qint(r, depth - 1)) + ")";
    case 6: {
      static const char* fns[] = {"sin", "cos", "tan", "asin", "acos", "atan", "exp", "log"};
      return mfn(fns[r.pick(8)]) + "(" + (r.pick(4) ? gen_qflt(r, depth - 1) : gen_qint(r, depth - 1)) + ")";
    }
    case 7: {
      std::string l = gen_qflt(r, depth - 1);
      return mfn("atan") + "(" + l + ", " + (r.pick(2) ? gen_qflt(r, depth - 1) : gen_qint(r, depth - 1)) + ")";
    }
    case 8: return "(" + gen_qint(r, depth - 1) + " * 0.25)";
    default: return "(-" + gen_qflt(r, depth - 1) + ")";
  }
}
static std::string gen_qstmt(Rng& r, int depth, int& wcount) {
  switch (depth > 0 ? r.pick(7) : r.pick(4)) {
    case 0: return "a = " + gen_qint(r, 3) + "\n";
    case 1: return "x = " + gen_qflt(r, 3) + "\n";
    case 2: {
      std::string bi = gen_qint(r, 2);
      return "b = (b + " + bi + ") % 100000 y = y * 0.5 + " + gen_qflt(r, 2) + "\n";
    }
    case 3: {
      std::string w = "w" + std::to_string(wcount++);
      std::string e = gen_qint(r, 3);
      return "do local " + w + " = " + e + " if " + w + " > " + gen_qint(r, 1) + " then n = n + 1 end end\n";
    }
    case 4: {
      static const char* ops[] = {"<", "<=", ">", ">=", "==", "~="};
      std::string l = r.pick(2) ? gen_qint(r, 2) : gen_qflt(r, 2);
      std::string op = ops[r.pick(6)];
      std::string rhs = r.pick(2) ? gen_qint(r, 2) : gen_qflt(r, 2);
      std::string th = gen_qstmt(r, depth - 1, wcount);
      return "if " + l + " " + op + " " + rhs + " then " + th + " else " + gen_qstmt(r, depth - 1, wcount) + " end\n";
    }
    case 5: {
      std::string w = "w" + std::to_string(wcount++);
      return "do local " + w + " = " + gen_qflt(r, 3) + " if " + w + " == " + w + " then n = n + 1 end end\n";
    }
    default: return "for j = 1, " + std::to_string(1 + r.pick(3)) + " do " + gen_qstmt(r, depth - 1, wcount) + "end\n";
  }
}
static std::string gen_math_program(Rng& r) {
  static const char* ints[] = {"0", "7", "-3", "100"};
  static const char* flts[] = {"0.5", "-0.0", "2.25", "-3.0", "0.0", "1e15"};
  int wcount = 0;
  std::string body;
  int count = 2 + r.pick(3);
  for (int k = 0; k < count; ++k) body += gen_qstmt(r, 2, wcount);
  std::string head = math_mode == 1 ? "local floor, ceil, min, max, abs, fmod, tointeger, sqrt = math.floor, math.ceil, math.min, math.max, math.abs, "
                                      "math.fmod, math.tointeger, math.sqrt\n"
                                      "local sin, cos, tan, asin, acos, atan, exp, log = math.sin, math.cos, math.tan, math.asin, math.acos, math.atan, "
                                      "math.exp, math.log\n"
                                    : "";
  std::string a0 = ints[r.pick(4)], b0 = ints[r.pick(4)], x0 = flts[r.pick(6)], y0 = flts[r.pick(6)];
  return head + "local a, b, n = " + a0 + ", " + b0 + ", 0\nlocal x, y = " + x0 + ", " + y0 + "\nlocal nan, inf = 0.0 / 0.0, 1.0 / 0.0\n" +
         "for i = 1, " + std::to_string(3 + r.pick(30)) + " do\n" + body + "end\nreturn a, b, n, x, y";
}

static void generated_math_section(bool avail) {
  const int kPrograms = 600;
  Rng r{0x1F83D9ABFB41BD6BULL};
  unsigned long long compiled = 0, entries = 0, refused = 0, bailouts = 0;
  int fails = 0;
  for (int k = 0; k < kPrograms; ++k) {
    math_mode = k % 3;
    std::string code = gen_math_program(r);
    State P;
    P.open_libs();
    P.bind_globals = math_mode == 0;
    TierOptions off;
    off.mode = TierOptions::Off;
    P.enable_tier(off);
    std::string want = eval(P, code);
    State S;
    S.open_libs();
    S.bind_globals = math_mode == 0;
    S.feedback_warm = 1;
    jit_on(S);
    std::string got = eval(S, code);
    compiled += S.stats.jit_compiled;
    entries += S.stats.jit_entries;
    refused += S.stats.jit_refused;
    bailouts += S.stats.jit_bailouts;
    if (without_nan_sign(got) != without_nan_sign(want)) {
      ++fails;
      std::printf("FAIL generated math program %d:\n%s\n  got %s\n  want %s\n", k, code.c_str(), got.c_str(), want.c_str());
    }
  }
  CHECK(fails == 0);
  // (a third of the programs name the functions as fields, which a count run refuses)
  if (avail) CHECK(compiled >= static_cast<unsigned long long>(kPrograms * 2 / 3) && entries >= static_cast<unsigned long long>(kPrograms / 2) && bailouts >= 1);
  std::printf("%s %d generated math programs: %llu loops compiled, %llu takeovers, %llu refused, %llu bailouts%s\n",
              fails ? "FAIL" : "ok  ", kPrograms, compiled, entries, refused, bailouts, fails ? " (FAILURES)" : "");
}

#if defined(__linux__)
static int prof_foreign_hits = 0;
static void prof_foreign_handler(int) { ++prof_foreign_hits; }
#endif

// The register moves of a region's code, as (destination, source) per instruction ((-1, -1) for any other instruction): mov r64, r64
// is REX.W 89 /r with mod 11 (Asm::mov_rr).
static std::vector<std::pair<int, int>> reg_moves(const nfcast::jit::prof::RegionProfile& p) {
  std::vector<std::pair<int, int>> mv;
  for (const nfcast::jit::prof::Insn& in : p.insns) {
    const std::uint8_t* c = p.bytes.data() + in.offset;
    if (in.length == 3 && (c[0] & 0xF8) == 0x48 && c[1] == 0x89 && (c[2] & 0xC0) == 0xC0)
      mv.emplace_back(((c[0] & 1) << 3) | (c[2] & 7), ((c[0] >> 2 & 1) << 3) | (c[2] >> 3 & 7));
    else
      mv.emplace_back(-1, -1);
  }
  return mv;
}

// The sampling profiler of the machine code (nfcast_jitprof.hpp, docs/notes/ast.md "JIT profile"). A hot loop runs with the profiler
// on until its code has samples (the timer counts the CPU time of this thread, so a busy machine slows the test, not the count);
// then the State is gone, its code unmapped, and the report must still name the loop, its line, and the line of its body. The
// counts are not compared with numbers: only that samples landed in the loop. With objdump on the PATH, the encoder's instruction
// starts (Code::insn_starts) are checked against objdump's decoding of every loop of the explicit cases, the table cases and a
// generated batch. The profiler must put back the SIGPROF handler it found.
static void profile_section() {
  namespace prof = nfcast::jit::prof;
  std::printf("-- profile\n");
  if (!prof::available()) {
    CHECK(!prof::start());
    CHECK(prof::report(prof::ReportOptions()).find("not available") != std::string::npos);
    std::printf("ok   the profiler is not available on this host\n");
    return;
  }
#if defined(__linux__)
  struct sigaction mine, before, after;
  std::memset(&mine, 0, sizeof mine);
  mine.sa_handler = prof_foreign_handler;
  sigemptyset(&mine.sa_mask);
  sigaction(SIGPROF, &mine, &before);
#endif
  prof::reset();
  CHECK(prof::start(997));
  CHECK(prof::running());
  const char* name = "for loop at test:2 in main chunk";
  std::uint64_t got = 0;
  std::string result;
  long n = 10000000;
  for (int round = 0; round < 8 && got < 20; ++round, n *= 2) {
    State S;
    S.open_libs();
    jit_on(S);
    result = eval(S,
                  "local s = 0\n"
                  "for i = 1, " + std::to_string(n) + " do\n"
                  "  s = s + i * 3\n"
                  "  if s > 1000000 then s = s - 999999 end\n"
                  "end\n"
                  "return s");
    CHECK(S.stats.jit_compiled == 1 && S.stats.jit_entries == 1);
    got = prof::samples_of(name);
  }  // each State frees its loop's code here: the samples stay with the profiler
#if defined(__linux__)
  raise(SIGPROF);  // not the profiler's: goes on to the handler it found
  CHECK(prof_foreign_hits == 1);
#endif
  prof::stop();
  CHECK(!prof::running());
#if defined(__linux__)
  sigaction(SIGPROF, nullptr, &after);
  CHECK(after.sa_handler == prof_foreign_handler);
  sigaction(SIGPROF, &before, nullptr);
#endif
  prof::Totals t = prof::totals();
  CHECK(got > 0);
  CHECK(t.in_jit >= got && t.total == t.in_jit + t.outside);
  // The profile as data (for_each_profile): the hot loop's instructions cover its bytes, and their samples sum to its own. Its code
  // has no move undone by the next (`s = s + i * 3` stores s from RAX and the `if` reads it back into RAX across the label of the
  // statement's end, which no jump lands on: Asm::load).
  int regions = 0;
  bool covered = true, no_undone = true;
  std::uint64_t listed = 0;
  prof::for_each_profile([&](const prof::RegionProfile& p) {
    if (p.name == name) {
      std::vector<std::pair<int, int>> mv = reg_moves(p);
      for (std::size_t i = 1; i < mv.size(); ++i)
        if (mv[i].first >= 0 && mv[i].first == mv[i - 1].second && mv[i].second == mv[i - 1].first) no_undone = false;
    }
    ++regions;
    std::uint32_t at = 0;
    std::uint64_t sum = 0;
    for (const prof::Insn& in : p.insns) {
      covered = covered && in.offset == at && in.length > 0;
      at += in.length;
      sum += in.samples;
    }
    covered = covered && at == p.bytes.size() && sum == p.samples && p.freed;
    if (p.name == name) listed += p.samples;
  });
  CHECK(regions >= 1 && covered && listed >= got && listed > 0);
  CHECK(no_undone);
  prof::ReportOptions o;
  std::string rep = prof::report(o);
  CHECK(rep.find(name) != std::string::npos);
  CHECK(rep.find("code freed") != std::string::npos);
  CHECK(rep.find("by line: line ") != std::string::npos);
  // Lines 2 (the loop's step and test), 3 and 4 (the body) are the only ones the loop's code has: whichever has samples is named.
  CHECK(rep.find("line 3 ") != std::string::npos || rep.find("line 4 ") != std::string::npos || rep.find("line 2 ") != std::string::npos);
  CHECK(rep.find("line 1 ") == std::string::npos && rep.find("line 5 ") == std::string::npos);
  std::printf("ok   a hot loop: %llu of %llu samples in its code (%s)\n", static_cast<unsigned long long>(got),
              static_cast<unsigned long long>(t.total), result.c_str());
  if (std::getenv("NFCAST_JIT_PROFILE_SHOW")) std::printf("%s", rep.c_str());

  // The instruction starts against objdump: every loop compiled while the profiler runs is registered, with or without samples.
  bool have_objdump = std::system("objdump --version > /dev/null 2>&1") == 0;
  if (!have_objdump) {
    std::printf("skip the instruction starts against objdump: no objdump on the PATH\n");
  } else {
    prof::reset();
    CHECK(prof::start(997));
    int loops = 0;
    auto run = [&loops](const std::string& code, bool tables) {
      State S;
      S.open_libs();
      if (tables) jit_on_tables(S);
      else jit_on(S);
      eval(S, code);
      loops += static_cast<int>(S.stats.jit_compiled);
    };
    for (const Case& c : cases) run(c.code, false);
    for (const TabCase& c : tab_cases) run(c.code, true);
    Rng r{0x0123456789ABCDEFULL};
    for (int k = 0; k < 40; ++k) {
      gen_bits = k % 4 == 1;
      gen_float = k % 4 == 2;
      gen_mixed = k % 4 == 3;
      run(gen_mixed ? gen_mixed_program(r) : gen_float ? gen_float_program(r) : gen_program(r), false);
    }
    gen_bits = gen_float = gen_mixed = false;
    prof::stop();
    prof::ReportOptions all;
    all.all = true;
    all.disasm = true;
    all.context = -1;
    std::string full = prof::report(all);
    // No jump goes to the next instruction (Asm::bind takes those out).
    int to_next = 0;
    prof::for_each_profile([&to_next](const prof::RegionProfile& p) {
      for (const prof::Insn& in : p.insns) {
        const std::uint8_t* c = p.bytes.data() + in.offset;
        if (in.length == 5 && c[0] == 0xE9 && c[1] == 0 && c[2] == 0 && c[3] == 0 && c[4] == 0) ++to_next;
      }
    });
    CHECK(to_next == 0);
    bool agree = full.find("disagrees") == std::string::npos && full.find("no disassembly") == std::string::npos;
    CHECK(agree);
    CHECK(loops >= 100);
    if (!agree) {
      for (std::size_t p = full.find("disagrees"); p != std::string::npos; p = full.find("disagrees", p + 1)) {
        std::size_t h = full.rfind("\n[", p);
        std::printf("  %s\n", full.substr(h + 1, full.find('\n', h + 1) - h - 1).c_str());
      }
    }
    std::printf("%s the encoder's instruction starts of %d loops are objdump's\n", agree ? "ok  " : "FAIL", loops);
  }
  prof::reset();
  CHECK(prof::totals().total == 0);
}

// The counters of the loops (nfcast_jitprof.hpp, "count"; docs/notes/ast.md, "JIT counts"). Last, because counting stays on for every loop
// compiled after count::enable. A loop with a branch taken on every other iteration: the instructions of its condition run once per
// iteration the code ran (the first one ran in the interpreter: loop_threshold 1), those of the branch half as often, and the counts of
// a loop whose State is gone are kept. Every case, table case and generated program then runs again with its counters: same results
// (run.sh also runs this whole test with NFCAST_JIT_COUNT, so the objdump check covers the code with its counters).
static void count_section(bool avail) {
  namespace count = nfcast::jit::count;
  count::enable("");
  CHECK(count::enabled());
  count::reset();
  std::string res;
  {
    State S;
    S.open_libs();
    jit_on(S);
    res = eval(S,
               "local s = 0\n"
               "for i = 1, 1000 do\n"
               "  if i % 2 == 0 then\n"
               "    s = s + 1\n"
               "  end\n"
               "end\n"
               "return s");
  }
  CHECK(res == "500");
  if (!avail) {
    std::printf("skip the JIT's counters: the JIT is not available on this host\n");
    return;
  }
  int loops = 0;
  bool cond_ok = true, branch_ok = true, freed = true;
  std::uint64_t ir = 0;
  // The code runs iterations 2 to 1000 (the first ran in the interpreter: loop_threshold 1). Every instruction of line 4 (the branch) runs
  // on the 500 even ones; every one of line 3 (the condition) on all 999, or on the 499 odd ones (the way past the branch), or never
  // (the deopt of `%` by zero).
  count::for_each([&](const count::LoopCounts& lc) {
    ++loops;
    freed = freed && lc.freed;
    ir = lc.ir;
    int n3 = 0, n4 = 0;
    std::uint64_t sum = 0;
    for (std::size_t k = 0; k < lc.insn_counts.size(); ++k) {
      std::uint64_t n = lc.insn_counts[k];
      sum += n;
      if (lc.insn_lines[k] == 3) {
        ++n3;
        if (n != 999 && n != 499 && n != 0) cond_ok = false;
      }
      if (lc.insn_lines[k] == 4) {
        ++n4;
        if (n != 500) branch_ok = false;
      }
    }
    if (sum != lc.ir || n3 == 0) cond_ok = false;
    if (n4 == 0) branch_ok = false;
  });
  CHECK(loops == 1 && freed && ir > 0 && cond_ok && branch_ok);
  std::printf("%s the counters of a loop: %llu instructions retired, line 3 on every iteration (or the odd ones), line 4 on every other one, kept after the "
              "State is gone\n", loops == 1 && freed && cond_ok && branch_ok ? "ok  " : "FAIL", static_cast<unsigned long long>(ir));
  int same = 0, total = 0;
  for (const Case& c : cases) {
    State A, B;
    A.open_libs();
    B.open_libs();
    jit_on(B);
    ++total;
    same += without_nan_sign(eval(A, c.code)) == without_nan_sign(eval(B, c.code));
  }
  Rng r{0xFEEDFACE12345678ULL};
  for (int k = 0; k < 60; ++k) {
    gen_bits = k % 4 == 1;
    gen_float = k % 4 == 2;
    gen_mixed = k % 4 == 3;
    std::string code = gen_mixed ? gen_mixed_program(r) : gen_float ? gen_float_program(r) : gen_program(r);
    State A, B;
    A.open_libs();
    B.open_libs();
    jit_on(B);
    ++total;
    same += without_nan_sign(eval(A, code)) == without_nan_sign(eval(B, code));
  }
  gen_bits = gen_float = gen_mixed = false;
  CHECK(same == total);
  std::uint32_t segs = 0, safe = 0;
  count::for_each([&](const count::LoopCounts& lc) {
    segs += lc.nseg;
    safe += lc.flag_safe;
  });
  std::printf("%s %d programs with the counters in their loops give the interpreter's results (%u segments, %u of them counted without "
              "touching the flags)\n", same == total ? "ok  " : "FAIL", total, segs, safe);
  count::reset();
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  // The default is off: no tier, no counters.
  {
    State S;
    S.open_libs();
    CHECK(S.tier == nullptr);
    CHECK(eval(S, "local s = 0 for i = 1, 100 do s = s + i end return s") == "5050");
    CHECK(S.stats.jit_compiled == 0 && S.stats.jit_entries == 0 && S.stats.jit_guard_misses == 0);
    CHECK(S.stats.jit_bailouts == 0 && S.stats.jit_refused == 0);
  }

  bool avail = nfcast::jit::available();
  std::printf("-- JIT %s on this host\n", avail ? "available (x86-64 Linux)" : "unavailable: every loop is refused");

  std::printf("-- loops\n");
  for (const Case& c : cases) {
    State P;
    P.open_libs();
    TierOptions off;
    off.mode = TierOptions::Off;
    P.enable_tier(off);
    std::string want = eval(P, c.code);

    State S;
    S.open_libs();
    jit_on(S);
    std::string got = eval(S, c.code);
    const nfcast::Stats& st = S.stats;
    bool same = got == want;
    CHECK(same);
    // A deopt (a zero divisor) is counted in jit_bailouts too: one for the DEOPT cases, none for the others.
    CHECK(st.jit_bailouts == st.jit_guard_misses + (avail && c.want == DEOPT ? 1 : 0));
    if (!same) std::printf("  %s: got %s, want %s\n", c.name, got.c_str(), want.c_str());
    if (!avail) {
      CHECK(st.jit_compiled == 0 && st.jit_entries == 0);
      CHECK(st.jit_refused >= 1);
    } else {
      switch (c.want) {
        case COMPILED: CHECK(st.jit_compiled >= 1 && st.jit_entries >= 1 && st.jit_guard_misses == 0 && st.jit_refused == 0); break;
        case ENTERED: CHECK(st.jit_compiled >= 1 && st.jit_entries >= 2 && st.jit_guard_misses == 0); break;
        case REFUSED: CHECK(st.jit_refused >= 1 && st.jit_entries == 0); break;
        case GUARD: CHECK(st.jit_guard_misses >= 1 && st.jit_entries == 0); break;
        case MIXED: CHECK(st.jit_compiled >= 1 && st.jit_entries >= 1 && st.jit_guard_misses >= 1); break;
        case VERSIONS:
          if (nfcast::jit::count::enabled()) CHECK(st.jit_versions == 0 && st.jit_guard_misses >= 1);  // (a count run keeps to one version)
          else CHECK(st.jit_compiled >= 2 && st.jit_versions >= 1 && st.jit_entries >= 2 && st.jit_guard_misses == 0);
          break;
        case DEOPT: CHECK(st.jit_compiled >= 1 && st.jit_bailouts == 1 && st.jit_guard_misses == 0 && st.jit_refused == 0); break;
        case ANY: break;
      }
    }
    std::printf("%s  %-62s %s  (compiled %llu, entries %llu, refused %llu, guard misses %llu)\n", same ? "ok  " : "FAIL",
                c.name, got.c_str(), static_cast<unsigned long long>(st.jit_compiled), static_cast<unsigned long long>(st.jit_entries),
                static_cast<unsigned long long>(st.jit_refused), static_cast<unsigned long long>(st.jit_guard_misses));
  }

  // A division by zero inside a function called under pcall: the loop of the function is compiled, the zero divisor is a deopt (the
  // interpreter raises the error from the statement, with the same message), and pcall catches it, with the JIT on or off. The
  // third call has no zero divisor and runs to its end (in the machine code, or as native code of the C tier once the tier has
  // compiled the function: the counters do not say which, so only the results are checked).
  // State::bind_globals (docs/notes/luajit.md, "Early binding"): `math.sqrt(x)` and `math.abs(x)` have a constant callee, which the code
  // lowers (sqrtsd; a negation or the sign bit cleared); `math.pi` is a float constant. The other math functions the code runs as
  // operations are in math_section; a bound library function that is not one of them (math.random) is refused.
  std::printf("-- library functions bound at load\n");
  {
    struct BindCase {
      const char* code;
      bool compiled;
    };
    const BindCase bind_cases[] = {
        {"local s, t = 0.0, 0\n"
         "for i = -3000, 3000 do s = s + math.sqrt(i * i + 1) * math.pi t = t + math.abs(i) end\n"
         "return s, t",
         true},
        {"local s, m = 0.0, 0\n"
         "for i = 1, 3000 do s = s + math.abs(i * -0.25) + math.sqrt(math.abs(1.5 - i)) m = m ~ math.abs(math.mininteger + i - 1) end\n"
         "return s, m, math.abs(math.mininteger), math.sqrt(-1) ~= math.sqrt(-1)",
         true},
        {"local s = 0\n"
         "for i = 1, 300 do s = s + math.floor(i / 7) end\n"
         "return s",
         true},
        {"local s = 0\n"
         "for i = 1, 300 do s = s + math.random(1, 1) end\n"
         "return s",
         false},
    };
    for (const BindCase& c : bind_cases) {
      State P;
      P.open_libs();
      std::string want = eval(P, c.code);
      State S;
      S.open_libs();
      S.bind_globals = true;
      jit_on(S);
      std::string got = eval(S, c.code);
      CHECK(got == want);
      if (got != want) std::printf("  got %s, want %s\n", got.c_str(), want.c_str());
      if (avail && c.compiled) CHECK(S.stats.jit_compiled >= 1 && S.stats.jit_entries >= 1 && S.stats.jit_refused == 0);
      if (avail && !c.compiled) CHECK(S.stats.jit_refused >= 1 && S.stats.jit_entries == 0);
      std::printf("ok    bound: %s  (compiled %llu, refused %llu)\n", got.c_str(), (unsigned long long)S.stats.jit_compiled,
                  (unsigned long long)S.stats.jit_refused);
    }
  }

  math_section(avail);
  generated_math_section(avail);

  std::printf("-- errors under pcall\n");
  {
    const char* code =
        "local function f(n)\n"
        "  local s = 0\n"
        "  for i = 1, n do s = s + 100 // (i - 5) end\n"
        "  return s\n"
        "end\n"
        "local function g(n)\n"
        "  local s = 0\n"
        "  for i = 1, n do s = s + (i & 7) + (100 % (i - 3)) end\n"
        "  return s\n"
        "end\n"
        "local ok1, e1 = pcall(f, 10)\n"
        "local ok2, e2 = pcall(g, 10)\n"
        "local ok3, e3 = pcall(f, 4)\n"
        "return ok1, e1, ok2, e2, ok3, e3";
    State P;
    P.open_libs();
    TierOptions off;
    off.mode = TierOptions::Off;
    P.enable_tier(off);
    std::string want = eval(P, code);
    State S;
    S.open_libs();
    jit_on(S);
    std::string got = eval(S, code);
    std::printf("  interpreter: %s\n  jit on:      %s\n", want.c_str(), got.c_str());
    CHECK(got == want);
    CHECK(want.rfind("false,", 0) == 0);  // the first error is caught by pcall, not raised out of the chunk
    CHECK(want.find("divide by zero") != std::string::npos);
    CHECK(want.find("'n%0'") != std::string::npos);  // the modulo error, from the second function
    CHECK(S.stats.jit_bailouts == S.stats.jit_guard_misses + (avail ? 2 : 0));  // the two zero divisors, the deopts
    if (avail) CHECK(S.stats.jit_compiled >= 2 && S.stats.jit_refused == 0);
  }

  // Calls (docs/notes/ast.md, "The calls"): a loop that calls a function. Each program must give the interpreter's result with the JIT
  // on and off (the callees count their calls in a global, which the results include); the counters say what the JIT did: the loop was
  // compiled (COMPILED) or refused (REFUSED), it stopped at a zero divisor (DEOPT), or a call's result was not the kind the loop
  // expected (mismatch: the interpreter finished that iteration and the loop went on from there).
  std::printf("-- calls\n");
  struct CallCase {
    const char* name;
    const char* code;
    Expect want;
    bool mismatch;
  };
  static const CallCase call_cases[] = {
      {"a global function with integer results, its calls counted",
       "calls = 0\nfunction g(x) calls = calls + 1 return x * 2 + 1 end\nlocal function run()\n  local s = 0\n"
       "  for i = 1, 300 do s = s + g(i) end\n  return s\nend\nreturn run(), calls",
       COMPILED, false},
      {"a global function with float results",
       "calls = 0\nfunction h(x) calls = calls + 1 return x * 0.5 + 0.25 end\nlocal function run()\n  local s = 0.0\n"
       "  for i = 1, 300 do s = s + h(i) end\n  return s\nend\nreturn run(), calls",
       COMPILED, false},
      {"a local function of the chunk, read by the loop in the chunk",
       "local function g(x) return x * 2 + 1 end\nlocal s = 0\nfor i = 1, 200 do s = s + g(i) end\nreturn s", COMPILED, false},
      {"a local function as an upvalue of the loop's function",
       "local function g(x) return x % 7 end\nlocal function run()\n  local s = 0\n  for i = 1, 200 do s = s + g(i) end\n  return s\nend\n"
       "return run()",
       COMPILED, false},
      {"a global native function (a library function, copied to a global)",
       "myabs = math.abs\nlocal function run()\n  local s = 0\n  for i = 1, 200 do s = s + myabs(i - 100) end\n  return s\nend\n"
       "return run()",
       COMPILED, false},
      {"a library function as a field: refused (the callee is not a name)",
       "local function run()\n  local s = 0\n  for i = 1, 200 do s = s + math.abs(i - 100) end\n  return s\nend\nreturn run()", REFUSED,
       false},
      {"a callee that raises an error: the error and the calls before it, under pcall",
       "calls = 0\nfunction g(x) calls = calls + 1 if x == 50 then error('boom ' .. x) end return x end\n"
       "local function run()\n  local s = 0\n  for i = 1, 100 do s = s + g(i) end\n  return s\nend\n"
       "local ok, e = pcall(run)\nreturn ok, e, calls",
       COMPILED, false},
      {"a callee that fails at a runtime operation (indexing a nil upvalue)",
       "local t = nil\nfunction g(x) if x == 30 then return t.x end return x end\nlocal function run()\n  local s = 0\n"
       "  for i = 1, 100 do s = s + g(i) end\n  return s\nend\nreturn pcall(run)",
       COMPILED, false},
      {"discarded results: the callee runs once per iteration",
       "calls = 0\nfunction g(x) calls = calls + 1 return x end\nlocal function run()\n  local s = 0\n"
       "  for i = 1, 100 do g(i) s = s + i end\n  return s\nend\nreturn run(), calls",
       COMPILED, false},
      {"a callee that changes a global, which the loop sees through its result",
       "k = 0\nfunction g() k = k + 1 return k end\nlocal function run()\n  local s = 0\n  for i = 1, 100 do local v = g() s = s + v end\n"
       "  return s, k\nend\nreturn run()",
       COMPILED, false},
      {"the loop reads an upvalue that the callee changes: refused, the interpreter runs it",
       "local u = 0\nlocal function bump() u = u + 1 return 1 end\nlocal function run()\n  local s = 0\n"
       "  for i = 1, 50 do s = s + bump() + u end\n  return s, u\nend\nreturn run()",
       REFUSED, false},
      {"a callee that replaces the global the loop calls",
       "function g(x) if x == 5 then g = function(y) return y * 100 end end return x end\nlocal function run()\n  local s = 0\n"
       "  for i = 1, 20 do s = s + g(i) end\n  return s\nend\nreturn run()",
       COMPILED, false},
      {"an integer local with float results: the interpreter finishes the odd iterations",
       "function g(x) if x % 2 == 0 then return x end return x + 0.5 end\nlocal function run()\n  local s = 0\n"
       "  for i = 1, 40 do s = s + g(i) end\n  return s\nend\nreturn run()",
       ANY, true},
      {"an assignment of float results to an integer local",
       "function g(x) if x > 3 then return x / 2 end return x end\nlocal function run()\n  local s = 0\n"
       "  for i = 1, 20 do s = g(i) end\n  return s\nend\nreturn run()",
       ANY, true},
      {"a float local with integer results",
       "function g(x) return x end\nlocal function run()\n  local s = 0.5\n  for i = 1, 30 do s = s + g(i) end\n  return s\nend\n"
       "return run()",
       ANY, true},
      {"nil as an operand: the arithmetic error of the interpreter, under pcall",
       "local function g(x) if x > 10 then return nil end return x end\nlocal function run()\n  local s = 0\n"
       "  for i = 1, 20 do s = s + g(i) end\n  return s\nend\nreturn pcall(run)",
       ANY, true},
      {"a table as an operand: the arithmetic error of the interpreter, under pcall",
       "local function g(x) if x > 10 then return {x} end return x end\nlocal function run()\n  local s = 0\n  for i = 1, 20 do s = s + g(i) end\n  return s\nend\n"
       "return pcall(run)",
       ANY, true},
      {"a string result that the arithmetic converts",
       "local function g(x) return tostring(x) end\nlocal function run()\n  local s = 0\n  for i = 1, 20 do s = s + g(i) end\n  return s\nend\n"
       "return run()",
       ANY, true},
      {"a call as an operand of a comparison in an if (the if is finished by the interpreter)",
       "function g(x) if x % 5 == 0 then return x + 0.5 end return x end\nlocal function run()\n  local n = 0\n"
       "  for i = 1, 40 do if g(i) > 20 then n = n + 1 end end\n  return n\nend\nreturn run()",
       ANY, true},
      {"no value returned (nil) as an operand: under pcall",
       "local function g(x) if x == 15 then return end return x end\nlocal function run()\n  local s = 0\n"
       "  for i = 1, 20 do s = s + g(i) end\n  return s\nend\nreturn pcall(run)",
       ANY, true},
      {"several values returned: the first one is kept",
       "function g(x) return x, x * 2 end\nlocal function run()\n  local s = 0\n  for i = 1, 30 do s = s + g(i) end\n  return s\nend\n"
       "return run()",
       COMPILED, false},
      {"a call of a float argument and an integer argument",
       "function g(x, y) return x + y * 2 end\nlocal function run()\n  local s = 0.5\n  local k = 3\n"
       "  for i = 1, 50 do s = s * 0.5 + g(s, k) end\n  return s\nend\nreturn run()",
       COMPILED, false},
      {"a call with six arguments",
       "function g(a, b, c, d, e, f) return a + b * c - d + e * f end\nlocal function run()\n  local s = 0\n"
       "  for i = 1, 50 do s = s + g(i, 2, 3, 4, i, 5) end\n  return s\nend\nreturn run()",
       COMPILED, false},
      {"a division by zero before a call in the same statement: the deopt, the calls before it counted",
       "calls = 0\nfunction g(x) calls = calls + 1 return x end\nlocal function run()\n  local s = 0\n"
       "  for i = 1, 20 do s = i // (i - 7) + g(i) end\n  return s\nend\nreturn pcall(run)",
       DEOPT, false},
      {"a division after a call in the same statement: refused",
       "local function g(x) return x end\nlocal function run()\n  local s = 0\n  for i = 1, 20 do s = (g(i) * 2) + i // (i % 3) end\n"
       "  return s\nend\nreturn pcall(run)",
       REFUSED, false},
      {"two calls in one statement: refused",
       "function g(x) return x end\nlocal function run()\n  local s = 0\n  for i = 1, 20 do s = g(i) + g(i + 1) end\n  return s\nend\n"
       "return run()",
       REFUSED, false},
      {"a call in an inner loop: the outer loop is refused, the inner loop is a loop of its own",
       "function g(x) return x end\nlocal function run()\n  local s = 0\n  for i = 1, 10 do for j = 1, 3 do s = s + g(j) end end\n"
       "  return s\nend\nreturn run()",
       ANY, false},
      {"a recursive function whose loop calls itself",
       "local depth = 0\nlocal function rec(n)\n  depth = depth + 1\n  if n == 0 then return 0 end\n  local s = 0\n"
       "  for i = 1, 3 do s = s + rec(n - 1) + i end\n  return s\nend\nreturn rec(4), depth",
       COMPILED, false},
  };
  for (const CallCase& c : call_cases) {
    State P;
    P.open_libs();
    TierOptions off;
    off.mode = TierOptions::Off;
    P.enable_tier(off);
    std::string want = eval(P, c.code);
    State S;
    S.open_libs();
    jit_on(S);
    std::string got = eval(S, c.code);
    const nfcast::Stats& st = S.stats;
    bool same = got == want;
    CHECK(same);
    if (!same) std::printf("  %s: got %s, want %s\n", c.name, got.c_str(), want.c_str());
    if (!avail) {
      CHECK(st.jit_compiled == 0 && st.jit_entries == 0 && st.jit_call_mismatches == 0);
    } else {
      switch (c.want) {
        case COMPILED: CHECK(st.jit_compiled >= 1 && st.jit_refused == 0); break;
        case REFUSED: CHECK(st.jit_refused >= 1); break;
        case DEOPT: CHECK(st.jit_compiled >= 1 && st.jit_bailouts == 1); break;
        default: break;
      }
      if (c.mismatch) CHECK(st.jit_call_mismatches >= 1 && st.jit_compiled >= 1);
      else CHECK(st.jit_call_mismatches == 0);
    }
    // A deopt is the only bailout, and the mismatches are not bailouts.
    CHECK(st.jit_bailouts == st.jit_guard_misses + (avail && c.want == DEOPT ? 1 : 0));
    std::printf("%s  %-62s %s  (compiled %llu, entries %llu, refused %llu, mismatches %llu)\n", same ? "ok  " : "FAIL", c.name,
                got.c_str(), static_cast<unsigned long long>(st.jit_compiled), static_cast<unsigned long long>(st.jit_entries),
                static_cast<unsigned long long>(st.jit_refused), static_cast<unsigned long long>(st.jit_call_mismatches));
  }
  // The table cases, and the generated table programs (see table_cases_section and generated_table_section).
  std::printf("-- table elements\n");
  table_cases_section(avail);
  table_cases_section(avail, true);
  memory_limit_section(avail);
  versions_section(avail);
  generated_table_section(avail);
  generated_table_section(avail, true);
  generated_table_section(avail, false, true);
  generated_table_section(avail, true, true);

  // Generated loops: each must agree with the interpreter, and (on this host) compile without a refusal. The second batch has
  // the bitwise operators and the shifts; the third has floats (gen_float_program); the fourth has integers and floats mixed, float
  // loops and integer loops with float limits (gen_mixed_program); the first is the same as before them.
  std::printf("-- generated loops\n");
  unsigned long long entries = 0, compiled = 0;
  int gen_fail = 0;
  const int kPrograms = 300;
  static const char* batch_names[] = {"arithmetic", "bitwise", "float", "mixed", "calls"};
  unsigned long long mismatches = 0;
  for (int batch = 0; batch < 5; ++batch) {
    gen_bits = batch == 1;
    gen_float = batch == 2;
    gen_mixed = batch == 3;
    gen_call = batch == 4;
    Rng r = batch == 0   ? Rng{0x9E3779B97F4A7C15ULL}
            : batch == 1 ? Rng{0x2545F4914F6CDD1DULL}
            : batch == 2 ? Rng{0x51AF2C8E0B3D96A7ULL}
            : batch == 3 ? Rng{0x7A3C5E91D2B4F687ULL}
                         : Rng{0x6C8E9CF570932BD5ULL};
    unsigned long long b_entries = 0, b_compiled = 0, b_mismatch = 0;
    int b_fail = 0;
    for (int k = 0; k < kPrograms; ++k) {
      std::string code = gen_call ? gen_call_program(r) : gen_mixed ? gen_mixed_program(r) : gen_float ? gen_float_program(r) : gen_program(r);
      State P;
      P.open_libs();
      TierOptions off;
      off.mode = TierOptions::Off;
      P.enable_tier(off);
      std::string want = eval(P, code);
      State S;
      S.open_libs();
      jit_on(S);
      std::string got = eval(S, code);
      b_entries += S.stats.jit_entries;
      b_compiled += S.stats.jit_compiled;
      b_mismatch += S.stats.jit_call_mismatches;
      bool same = gen_mixed ? without_nan_sign(got) == without_nan_sign(want) : got == want;
      bool ok = same && S.stats.jit_bailouts == S.stats.jit_guard_misses;
      if (avail && !gen_call) ok = ok && S.stats.jit_refused == 0;  // the calls batch has refused calls on purpose (a library function)
      if (!ok) {
        ++b_fail;
        std::printf("FAIL generated program %d (%s):\n%s\n  got %s\n  want %s\n", k, batch_names[batch],
                    code.c_str(), got.c_str(), want.c_str());
      }
    }
    gen_fail += b_fail;
    entries += b_entries;
    compiled += b_compiled;
    mismatches += b_mismatch;
    if (avail && batch < 4) CHECK(b_compiled >= static_cast<unsigned long long>(kPrograms) && b_entries >= static_cast<unsigned long long>(kPrograms));
    if (avail && batch == 4) CHECK(b_compiled >= static_cast<unsigned long long>(kPrograms / 2) && b_mismatch >= 1);
    std::printf("ok   %d %s generated programs: %llu loops compiled, %llu takeovers, %llu call mismatches%s\n", kPrograms,
                batch_names[batch], b_compiled, b_entries, b_mismatch, b_fail ? " (FAILURES)" : "");
  }
  gen_bits = false;
  gen_float = false;
  gen_mixed = false;
  gen_call = false;
  CHECK(gen_fail == 0);

  profile_section();
  count_section(nfcast::jit::available());

  if (failures) std::printf("%d of %d check(s) failed\n", failures, checks);
  else std::printf("all %d checks passed\n", checks);
  return failures ? 1 : 0;
}
