// BigInt: literals, arithmetic, comparisons with numbers and strings, conversions, BigInt64Array, DataView.
function log() { console.log(Array.prototype.slice.call(arguments).map(String).join(' ')); }
log(1n + 2n, 10n ** 30n, -7n / 2n, -7n % 2n, 7n - 10n, 2n * -3n, typeof 1n, 0x10n, 0b101n, 0o17n);
log(5n & 3n, 5n | 3n, 5n ^ 3n, ~5n, -5n & 3n, -5n | 3n, 1n << 70n, -(1n << 70n) >> 3n, -1n >> 100n, 123456789012345678901234567890n * 987654321098765432109876543210n);
log(1n < 2, 2 > 1n, 1n == 1, 1n === 1n, 1n == '1', '2' > 1n, 1n < 1.5, 2n > 1.5, 0n == false, !!0n, !!1n, 1n === 1);
log(BigInt(42), BigInt('0xff'), BigInt(' 12 '), BigInt(true), BigInt.asUintN(8, 257n), BigInt.asIntN(8, 255n), BigInt.asUintN(64, -1n), Number(2n ** 80n), Number(-3n));
log((255n).toString(16), (-255n).toString(2), String(10n), `${3n}`, 1n + 'a', Object(1n) + 1n, typeof Object(1n), JSON.stringify({ a: 1 }));
var x = 5n; x++; x += 2n; x **= 2n; --x; log(x, -x, [1n, 2n, 3n].includes(2n), new Map([[1n, 'one']]).get(1n), new Set([1n, 1n, 2n]).size, ({ 1n: 'k' })[1]);
for (var f of [() => 1n + 1, () => +1n, () => BigInt(1.5), () => BigInt('x'), () => 1n / 0n, () => 2n ** -1n, () => Math.abs(1n), () => JSON.stringify(1n), () => 1n >>> 1n, () => new BigInt(1), () => BigInt(undefined)]) { try { f(); log('no error'); } catch (e) { log(e.name); } }
log(2n ** 64n, (2n ** 64n).toString(36), BigInt(Number.MAX_SAFE_INTEGER) + 2n, BigInt(1e21), 9007199254740993n == 9007199254740992, Number(9007199254740993n));
log(parseInt('12n'), Number.isInteger(1n), [3n, 1n, 2n].sort().join(), [3n, 1n, 2n].sort((a, b) => (a < b ? -1 : 1)).join(), 1n ? 'y' : 'n', 0n || 'z');
var a = new BigInt64Array([1n, -2n, 2n ** 63n]); var u = new BigUint64Array(a.buffer);
log(a.join(), u.join(), a.length, BigInt64Array.BYTES_PER_ELEMENT, typeof a[0], a.map(x => x * 2n).join(), [...a.subarray(1)].join());
a.fill(5n); a.set([7n], 1); log(a, a.indexOf(7n), a.includes(5n), Array.from(a.slice(1)).join(), a.reduce((s, x) => s + x, 0n), new BigUint64Array([3n, 1n, 2n]).sort().join());
var dv = new DataView(new ArrayBuffer(16)); dv.setBigInt64(0, -1n); dv.setBigUint64(8, 2n ** 64n - 2n, true); log(dv.getBigInt64(0), dv.getBigUint64(0), dv.getBigUint64(8, true), dv.getInt8(8));
for (var f of [() => new BigInt64Array([1]), () => { a[0] = 1; }, () => new Int8Array([1n]), () => new BigInt64Array(new Int8Array(1)), () => a.fill(1)]) { try { f(); log('no error'); } catch (e) { log(e.name); } }
log(Object.prototype.toString.call(a), a.toString(), BigInt64Array.from([1n, 2n]).at(-1), BigInt64Array.of(9n)[0]);
