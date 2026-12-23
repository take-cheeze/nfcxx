// typed arrays: see the file's own lines; the expected output is Node.js's (regen.sh).
const j = x => JSON.stringify(Array.from(x));
var u8 = new Uint8Array([1, 2, 300, -1]); var f = new Float32Array(3); f[0] = 1.5; f[1] = 0.1; f[5] = 9;
console.log(j(u8), u8.length, u8.byteLength, j(f), f[5], 5 in f, 1 in f, Object.keys(u8).join(), u8 instanceof Uint8Array, Object.prototype.toString.call(u8));
var buf = new ArrayBuffer(8), dv = new DataView(buf), i32 = new Int32Array(buf), u16 = new Uint16Array(buf, 2, 2);
dv.setInt16(0, -2, true); dv.setFloat32(4, 1.25); console.log(j(new Uint8Array(buf)), i32[0], j(u16), dv.getFloat32(4), dv.getUint16(0, true), dv.getInt8(0), buf.byteLength, u16.byteOffset);
console.log(j(new Uint8ClampedArray([1.5, 2.5, 300, -5, NaN])), j(new Int8Array([127, 128, 255, 256])), j(new Float64Array([1 / 3])), j(new Uint32Array([-1])), j(Int16Array.from('123', Number)), j(Uint8Array.of(7, 8)));
var a = new Int16Array([5, 1, 4, -2]); console.log(j(a.sort()), j(a.map(x => x * 2)), j(a.filter(x => x > 0)), a.reduce((s, x) => s + x), a.indexOf(4), a.includes(9), a.join('-'), j(a.slice(1, 3)), j(a.subarray(2)), j(a.reverse()), a.at(-1));
var sub = a.subarray(1, 3); sub[0] = 99; console.log(j(a), sub.buffer === a.buffer, j(new Uint8Array(a.buffer, 2, 2)), [...a.keys()].join(), [...a.entries()].length);
var t = new Uint8Array(4); t.set([1, 2], 1); t.set(new Uint8Array([9]), 3); t.fill(7, 0, 1); console.log(j(t), j(t.copyWithin(0, 2)), Uint8Array.BYTES_PER_ELEMENT, Float64Array.prototype.BYTES_PER_ELEMENT, ArrayBuffer.isView(t), ArrayBuffer.isView(buf), j(new Uint8Array(buf.slice(4, 6))));
let s = 0; for (const v of new Float64Array([0.5, 0.25])) s += v; console.log(s, typeof Uint8Array, Object.getPrototypeOf(Uint8Array) === Object.getPrototypeOf(Int8Array), Object.getPrototypeOf(Uint8Array).name);
try { new Uint16Array(new ArrayBuffer(3)); } catch (e) { console.log(e.name); } try { Uint8Array(1); } catch (e) { console.log(e.name); }
var rb = new ArrayBuffer(4, { maxByteLength: 8 }), tr = new Uint8Array(rb); rb.resize(6); console.log(tr.length, rb.resizable, rb.maxByteLength);
