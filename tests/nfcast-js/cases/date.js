// Date: local time is UTC in nfcast-js, so regen.sh runs Node.js with TZ=UTC.
const log = (...a) => console.log(a.map(String).join(' | '));
const d = new Date(Date.UTC(2026, 11, 23, 14, 5, 9, 42));
log(d.getTime(), d.toISOString(), d.toString(), d.toUTCString(), d.toDateString(), d.toTimeString(), JSON.stringify({ d }));
log(d.getFullYear(), d.getMonth(), d.getDate(), d.getDay(), d.getHours(), d.getMinutes(), d.getSeconds(), d.getMilliseconds(), d.getTimezoneOffset(), d.getUTCDay());
log(new Date(0).toISOString(), new Date(2020, 1, 29).toISOString(), new Date(99, 0).getFullYear(), new Date('2024-02-29T12:30:00Z').getTime(), new Date('2024-02-29').getTime(), new Date('2024-02-29T12:30:00+09:00').toISOString());
log(Date.parse('Tue Dec 23 2026 14:05:09 GMT+0000 (Coordinated Universal Time)'), Date.parse('Wed, 23 Dec 2026 14:05:09 GMT'), Date.parse('nope'), new Date(NaN).getTime(), String(new Date(NaN)), new Date(8.64e15 + 1).getTime());
const e = new Date(d); e.setMonth(13, 31); e.setHours(25); e.setFullYear(2000, 1, 29); log(e.toISOString(), e.setDate(0), e.toISOString(), e.setMilliseconds(1500), e.setTime(86400000), e.setUTCMinutes(90, 61));
log(d - new Date(2026, 0, 1), d > e, +d === d.valueOf(), typeof (d + 1), d + 1 === d.toString() + '1', `${d}` === d.toString(), d[Symbol.toPrimitive]('number'), new Date(2026, 0, 31, 24).toISOString());
log(new Date(-1).toISOString(), new Date(-62198755200000).toISOString(), new Date(Date.UTC(-1, 0)).toISOString(), new Date(Date.UTC(275760, 8, 13)).toISOString(), Object.prototype.toString.call(d), d instanceof Date, typeof Date.now(), Date.length);
try { new Date(NaN).toISOString(); } catch (x) { log(x.name); } log(new Date(NaN).toJSON(), Date.UTC(2026), Date.UTC(), new Date(2026, 5).getDay(), new Date(1e81).getTime());
