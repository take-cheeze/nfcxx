// nfcast-js: Temporal (docs/notes/nfcast-js.md). It is JavaScript like the prelude, but
// compiled only once a program mentions it (see want_temporal), since few do and it is a large part of the built-ins.
#include <chrono>

#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

#define FN(name) static NRes name(State& S, const CallArgs& a, void* data)

static std::string name_arg(const CallArgs& a) { return utf16_to_utf8(as_str(a[0])->s); }
static Value name_value(StateImpl& I, const std::string& s) { return s.empty() ? Value() : sv(I.new_str_utf8(s)); }

FN(tz_name_fn) { return NRes::ret(name_value(*S.I, tz_name(name_arg(a)))); }
FN(tz_primary_fn) { return NRes::ret(name_value(*S.I, tz_primary(name_arg(a)))); }
FN(tz_local_fn) { return NRes::ret(name_value(*S.I, tz_local())); }
FN(tz_offset_fn) { return NRes::ret(Value::number(static_cast<double>(tz_offset(name_arg(a), static_cast<std::int64_t>(a[1].n))))); }
FN(tz_transition_fn) {
  std::int64_t at;
  if (!tz_transition(name_arg(a), static_cast<std::int64_t>(a[1].n), S.I->truthy(a[2]), at)) return NRes::ret();
  return NRes::ret(Value::number(static_cast<double>(at)));
}
// Now, in microseconds.
FN(now_us) {
  using namespace std::chrono;
  return NRes::ret(Value::number(static_cast<double>(duration_cast<microseconds>(system_clock::now().time_since_epoch()).count())));
}

const char kTemporal[] = R"JS((function (def, G) {
  'use strict';
  var Object = globalThis.Object, String = globalThis.String, Number = globalThis.Number, Math = globalThis.Math, Symbol = globalThis.Symbol, BigInt = globalThis.BigInt,
      TypeError = globalThis.TypeError, RangeError = globalThis.RangeError;
  var rxExec = G.regExec, trunc = Math.trunc, floor = Math.floor, abs = Math.abs, min = Math.min, gopd = Object.getOwnPropertyDescriptor, defp = Object.defineProperty;
  function rx(re, s) { return rxExec.call(re, s); }
  function isObj(x) { return (typeof x === 'object' && x !== null) || typeof x === 'function'; }
  function bad(m) { throw new RangeError(m); }

  // ---- numbers and units ----
  var US = 1000n, MS = 1000000n, SEC = 1000000000n, MIN = 60n * SEC, HOUR = 60n * MIN, DAY = 24n * HOUR, MAX_NS = 100000000n * DAY, MAX_SPAN = 9007199254740992n * SEC;
  var UNITS = ['year', 'month', 'week', 'day', 'hour', 'minute', 'second', 'millisecond', 'microsecond', 'nanosecond'];
  var LEN = { __proto__: null, day: DAY, hour: HOUR, minute: MIN, second: SEC, millisecond: MS, microsecond: US, nanosecond: 1n };
  var DUR = ['years', 'months', 'weeks', 'days', 'hours', 'minutes', 'seconds', 'milliseconds', 'microseconds', 'nanoseconds'];
  var DUR_SORTED = ['days', 'hours', 'microseconds', 'milliseconds', 'minutes', 'months', 'nanoseconds', 'seconds', 'weeks', 'years'];
  var TIME = ['hour', 'microsecond', 'millisecond', 'minute', 'nanosecond', 'second'];
  function rank(u) { for (var i = 0; i < 10; i++) if (UNITS[i] === u) return i; return -1; }
  function larger(a, b) { return rank(a) < rank(b) ? a : b; }
  function isCal(u) { return rank(u) < 3; }
  function isDate(u) { return rank(u) < 4; }
  function sgn(x) { return x > 0 ? 1 : x < 0 ? -1 : 0; }
  function babs(x) { return x < 0n ? -x : x; }
  function fdiv(a, b) { var q = a / b; return a % b !== 0n && a < 0n ? q - 1n : q; }
  // N / D (D > 0) as the nearest Number.
  function ratio(n, d) {
    if (n % d === 0n) return Number(n / d);
    var neg = n < 0n, s = (neg ? -n : n) << 128n, q = s / d;
    if (s % d !== 0n) q |= 1n;
    var r = Number(q) / 340282366920938463463374607431768211456;
    return neg ? -r : r;
  }
  // Whether rounding goes away from zero: NEG, the sign; C: how the rest compares to a half; ODD: the lower multiple is.
  function goesUp(mode, neg, c, odd) {
    switch (mode) {
      case 'ceil': return !neg;
      case 'floor': return neg;
      case 'expand': return true;
      case 'trunc': return false;
    }
    if (c !== 0) return c > 0;
    return mode === 'halfExpand' || (mode === 'halfCeil' ? !neg : mode === 'halfFloor' ? neg : mode === 'halfEven' && odd);
  }
  function round(x, inc, mode) {
    var neg = x < 0n, a = neg ? -x : x, r = a % inc;
    if (r === 0n) return x;
    var q = a / inc;
    if (goesUp(mode, neg, sgn(2n * r - inc), q % 2n === 1n)) q += 1n;
    return neg ? -(q * inc) : q * inc;
  }
  // The same as if X were positive: what a time before 1970 rounds to is as after it.
  function roundPos(x, inc, mode) {
    var q = fdiv(x, inc), r = x - q * inc;
    if (r !== 0n && goesUp(mode, false, sgn(2n * r - inc), q % 2n !== 0n)) q += 1n;
    return q * inc;
  }
  function toInt(v) {
    v = +v;
    if (v !== v || v === Infinity || v === -Infinity) bad('A finite number is needed');
    return trunc(v) + 0;
  }
  function toPos(v) { v = toInt(v); if (v < 1) bad('A positive number is needed'); return v; }
  function toIntegral(v) { v = +v; if (!Number.isInteger(v)) bad('A Duration\'s fields are integers'); return v + 0; }
  // ToPrimitive with the hint string, which must give a string.
  function toStr(v) {
    if (isObj(v)) {
      var f = v[Symbol.toPrimitive], r;
      if (f !== undefined && f !== null) {
        r = f.call(v, 'string');
        if (isObj(r)) throw new TypeError('Cannot convert object to primitive value');
        v = r;
      } else {
        f = v.toString;
        r = typeof f === 'function' ? f.call(v) : v;
        if (isObj(r)) { f = v.valueOf; if (typeof f === 'function') r = f.call(v); }
        if (isObj(r)) throw new TypeError('Cannot convert object to primitive value');
        v = r;
      }
    }
    if (typeof v !== 'string') throw new TypeError('A string is needed');
    return v;
  }

  // ---- options ----
  function options(o) {
    if (o === undefined) return { __proto__: null };
    if (!isObj(o)) throw new TypeError('Options must be an object');
    return o;
  }
  function option(o, key, allowed, dflt) {
    var v = o[key];
    if (v === undefined) { if (dflt === undefined) bad(key + ' is required'); return dflt; }
    v = `${v}`;
    for (var i = 0; i < allowed.length; i++) if (allowed[i] === v) return v;
    bad('Invalid value for option ' + key + ': ' + v);
  }
  var OVERFLOW = ['constrain', 'reject'], DISAMB = ['compatible', 'earlier', 'later', 'reject'], OFFSET = ['prefer', 'use', 'ignore', 'reject'], SHOWCAL = ['auto', 'always', 'never', 'critical'],
      MODES = ['ceil', 'floor', 'expand', 'trunc', 'halfCeil', 'halfFloor', 'halfExpand', 'halfTrunc', 'halfEven'], NEGATED = { __proto__: null, ceil: 'floor', floor: 'ceil', halfCeil: 'halfFloor', halfFloor: 'halfCeil' };
  function overflowOf(o) { return option(o, 'overflow', OVERFLOW, 'constrain'); }
  function modeOf(o, dflt) { return option(o, 'roundingMode', MODES, dflt); }
  function incOf(o) {
    var v = o.roundingIncrement;
    if (v === undefined) return 1;
    v = toInt(v);
    if (v < 1 || v > 1e9) bad('roundingIncrement is out of range');
    return v;
  }
  // The unit named by an option, in the singular; undefined when absent.
  function unitOf(o, key, required) {
    var v = o[key];
    if (v === undefined) { if (required) bad(key + ' is required'); return undefined; }
    v = `${v}`;
    if (v === 'auto') return v;
    for (var i = 0; i < 10; i++) if (UNITS[i] === v || DUR[i] === v) return UNITS[i];
    bad('Invalid unit for ' + key + ': ' + v);
  }
  // U must be from the unit FROM to the unit TO (or `auto`, where that is allowed).
  function within(u, from, to, auto) {
    if (u === undefined || (auto && u === 'auto')) return;
    var r = rank(u);
    if (r < 0 || r < from || r > to) bad('The unit ' + u + ' is not allowed here');
  }
  function digitsOf(o) {
    var v = o.fractionalSecondDigits;
    if (v === undefined) return 'auto';
    if (typeof v !== 'number') { if (`${v}` !== 'auto') bad('fractionalSecondDigits must be auto or 0 to 9'); return 'auto'; }
    v = floor(v);
    if (!(v >= 0 && v <= 9)) bad('fractionalSecondDigits must be auto or 0 to 9');
    return v;
  }
  // [the digits shown ('minute': no seconds), the unit and increment rounded to]
  function precisionOf(smallest, digits) {
    switch (smallest) {
      case 'minute': return ['minute', 'minute', 1];
      case 'second': return [0, 'second', 1];
      case 'millisecond': return [3, 'millisecond', 1];
      case 'microsecond': return [6, 'microsecond', 1];
      case 'nanosecond': return [9, 'nanosecond', 1];
    }
    if (digits === 'auto') return ['auto', 'nanosecond', 1];
    if (digits === 0) return [0, 'second', 1];
    return digits <= 3 ? [digits, 'millisecond', 10 ** (3 - digits)] : digits <= 6 ? [digits, 'microsecond', 10 ** (6 - digits)] : [digits, 'nanosecond', 10 ** (9 - digits)];
  }
  function maxInc(u) { var r = rank(u); return r < 4 ? undefined : r === 4 ? 24 : r < 7 ? 60 : 1000; }
  function checkInc(inc, dividend, inclusive) {
    if (inc > (inclusive ? dividend : dividend > 1 ? dividend - 1 : 1) || dividend % inc !== 0) bad('Invalid roundingIncrement ' + inc);
  }
  // until (SINCE: since), over units FROM to TO without the ones NOT.
  function differenceSettings(since, o, from, to, not, fallback, largestDefault) {
    var largest = unitOf(o, 'largestUnit'), inc = incOf(o), mode = modeOf(o, 'trunc'), smallest = unitOf(o, 'smallestUnit');
    within(largest, from, to, true);
    if (largest === undefined) largest = 'auto';
    if (not.indexOf(largest) >= 0) bad('The unit ' + largest + ' is not allowed here');
    if (since) mode = NEGATED[mode] || mode;
    within(smallest, from, to);
    if (smallest === undefined) smallest = fallback;
    if (not.indexOf(smallest) >= 0) bad('The unit ' + smallest + ' is not allowed here');
    if (largest === 'auto') largest = larger(largestDefault, smallest);
    if (larger(largest, smallest) !== largest) bad('smallestUnit is larger than largestUnit');
    var max = maxInc(smallest);
    if (max !== undefined) checkInc(inc, max, false);
    return { largest: largest, smallest: smallest, inc: inc, mode: mode };
  }
  // round's and total's argument: an options object, or a string for its unit.
  function unitArg(o, key) {
    if (o === undefined) throw new TypeError('An options object or a unit is needed');
    return typeof o === 'string' ? { __proto__: null, [key]: o } : options(o);
  }

  // ---- ISO dates and times: { y, m, d } and { h, mi, s, ms, us, ns }, together in a date-time ----
  function epochDays(y, m, d) {
    if (m <= 2) y--;
    var era = floor(y / 400), yoe = y - era * 400;
    return era * 146097 + yoe * 365 + floor(yoe / 4) - floor(yoe / 100) + floor((153 * (m > 2 ? m - 3 : m + 9) + 2) / 5) + d - 1 - 719468;
  }
  function fromDays(z) {
    z += 719468;
    var era = floor(z / 146097), doe = z - era * 146097, yoe = floor((doe - floor(doe / 1460) + floor(doe / 36524) - floor(doe / 146096)) / 365);
    var doy = doe - (365 * yoe + floor(yoe / 4) - floor(yoe / 100)), mp = floor((5 * doy + 2) / 153), m = mp < 10 ? mp + 3 : mp - 9;
    return { y: yoe + era * 400 + (m <= 2 ? 1 : 0), m: m, d: doy - floor((153 * mp + 2) / 5) + 1 };
  }
  function daysOf(d) { return epochDays(d.y, d.m, d.d); }
  function leap(y) { return (y % 4 === 0 && y % 100 !== 0) || y % 400 === 0; }
  function monthDays(y, m) { return m === 2 ? (leap(y) ? 29 : 28) : m === 4 || m === 6 || m === 9 || m === 11 ? 30 : 31; }
  function addDays(d, n) {
    if (abs(n) > 1e9) bad('The date is out of range');
    return fromDays(daysOf(d) + n);
  }
  function cmpDate(a, b) { return sgn(a.y - b.y) || sgn(a.m - b.m) || sgn(a.d - b.d); }
  function timeNs(t) { return BigInt(t.h * 3600 + t.mi * 60 + t.s) * SEC + BigInt(t.ms * 1000000 + t.us * 1000 + t.ns); }
  function fromNs(n) {  // n: 0 to a day
    var s = Number(n / SEC), r = Number(n % SEC);
    return { h: floor(s / 3600), mi: floor(s / 60) % 60, s: s % 60, ms: floor(r / 1000000), us: floor(r / 1000) % 1000, ns: r % 1000 };
  }
  var MIDNIGHT = { h: 0, mi: 0, s: 0, ms: 0, us: 0, ns: 0 };
  function join(d, t) { return { y: d.y, m: d.m, d: d.d, h: t.h, mi: t.mi, s: t.s, ms: t.ms, us: t.us, ns: t.ns, cal: d.cal }; }
  function utc(dt) { return BigInt(daysOf(dt)) * DAY + timeNs(dt); }
  function fromUtc(n) { var q = fdiv(n, DAY); return join(fromDays(Number(q)), fromNs(n - q * DAY)); }
  function cmpDT(a, b) { return cmpDate(a, b) || sgn(timeNs(a) - timeNs(b)); }
  function validDate(d) { if (abs(d.y) > 300000) return false; var n = daysOf(d); return n >= -100000001 && n <= 100000000; }
  function validDT(dt) { if (abs(dt.y) > 300000) return false; var n = utc(dt); return n > -MAX_NS - DAY && n < MAX_NS + DAY; }
  function validYM(d) { return !(d.y < -271821 || d.y > 275760 || (d.y === -271821 && d.m < 4) || (d.y === 275760 && d.m > 9)); }
  function validNs(n) { return n >= -MAX_NS && n <= MAX_NS; }
  function checkNs(n) { if (!validNs(n)) bad('The instant is out of range'); return n; }
  function checkDate(d) { if (!validDate(d)) bad('The date is out of range'); return d; }
  function checkDT(d) { if (!validDT(d)) bad('The date and time are out of range'); return d; }
  function checkDays(d) { if (abs(d.y) > 300000 || abs(daysOf(d)) > 1e8) bad('The date is out of range'); }
  function regulate(y, m, d, overflow) {
    if (overflow === 'reject') {
      if (m < 1 || m > 12 || d < 1 || d > monthDays(y, m)) bad('Invalid date');
      return { y: y, m: m, d: d };
    }
    m = m < 1 ? 1 : m > 12 ? 12 : m;
    return { y: y, m: m, d: d < 1 ? 1 : min(d, monthDays(y, m)) };
  }
  function regulateTime(h, mi, s, ms, us, ns, overflow) {
    if (overflow === 'reject') {
      if (!(h >= 0 && h < 24 && mi >= 0 && mi < 60 && s >= 0 && s < 60 && ms >= 0 && ms < 1000 && us >= 0 && us < 1000 && ns >= 0 && ns < 1000)) bad('Invalid time');
    } else {
      var clamp = function (v, top) { return v < 0 ? 0 : v > top ? top : v; };
      h = clamp(h, 23), mi = clamp(mi, 59), s = clamp(s, 59), ms = clamp(ms, 999), us = clamp(us, 999), ns = clamp(ns, 999);
    }
    return { h: h, mi: mi, s: s, ms: ms, us: us, ns: ns };
  }
  function balanceMonth(y, m) { y += floor((m - 1) / 12); m = (m - 1) % 12; return { y: y, m: (m < 0 ? m + 12 : m) + 1 }; }
  // [the time, the days it went past]
  function addTime(t, n) { n = timeNs(t) + n; var q = fdiv(n, DAY); return [fromNs(n - q * DAY), Number(q)]; }
  // A date (or date-time) may say its calendar in `cal`: what adds to it or counts from it goes by that one.
  var ISO = 'iso8601', CAL;
  function cals() { return CAL || (CAL = G.loadCalendars()(epochDays, fromDays, leap)); }
  function isISO(d) { return d.cal === undefined || d.cal === ISO; }
  function calOf(d) { return cals().of[d.cal]; }
  function view(d) { return d.view || (d.view = cals().view(calOf(d), daysOf(d))); }  // { y, m, d, code, day } in its calendar
  function dateAdd(d, dd, overflow) {
    if (!isISO(d) && (dd.years || dd.months)) {
      if (abs(dd.years) > 600000 || abs(dd.months) > 8000000) bad('The date is out of range');
      return checkDate(addDays(fromDays(cals().add(calOf(d), view(d), dd.years, dd.months, overflow)), dd.days + 7 * dd.weeks));
    }
    var ym = balanceMonth(d.y + dd.years, d.m + dd.months);
    if (abs(ym.y) > 300000) bad('The date is out of range');
    return checkDate(addDays(regulate(ym.y, ym.m, d.d, overflow), dd.days + 7 * dd.weeks));
  }
  function dates(years, months, weeks, days) { return { years: years, months: months, weeks: weeks, days: days }; }
  var ZERO = dates(0, 0, 0, 0);
  // CalendarDateUntil
  function dateUntil(a, b, largest) {
    var sign = -cmpDate(a, b), years = 0, months = 0, weeks = 0, days;
    if (sign === 0) return ZERO;
    if (!isISO(a) && (largest === 'year' || largest === 'month')) {
      var r = cals().until(calOf(a), view(a), view({ y: b.y, m: b.m, d: b.d, cal: a.cal }), largest);
      return dates(r[0], r[1], 0, r[2]);
    }
    // whether N months on from a is past b (the day is not brought into the month)
    function past(n) { var ym = balanceMonth(a.y, a.m + n); return sign * (sgn(ym.y - b.y) || sgn(ym.m - b.m) || sgn(a.d - b.d)) > 0; }
    if (largest === 'year' || largest === 'month') {
      var n = (b.y - a.y) * 12 + b.m - a.m;
      if (n !== 0 && past(n)) n -= sign;
      if (largest === 'year') { years = trunc(n / 12) + 0; months = n - years * 12; }
      else months = n;
    }
    var ym = balanceMonth(a.y + years, a.m + months), from = regulate(ym.y, ym.m, a.d, 'constrain');
    days = daysOf(b) - daysOf(from);
    if (largest === 'week') { weeks = trunc(days / 7) + 0; days -= weeks * 7; }
    return dates(years, months, weeks, days);
  }
  function dayOfYear(d) { return daysOf(d) - epochDays(d.y, 1, 1) + 1; }
  function dayOfWeek(d) { var w = (daysOf(d) + 3) % 7; return (w < 0 ? w + 7 : w) + 1; }
  function weekOf(d) {  // [week, its year]
    var week = floor((dayOfYear(d) - dayOfWeek(d) + 10) / 7), last = function (y) { var j = dayOfWeek({ y: y, m: 1, d: 1 }); return j === 4 || (j === 3 && leap(y)) ? 53 : 52; };
    return week < 1 ? [last(d.y - 1), d.y - 1] : week > last(d.y) ? [1, d.y + 1] : [week, d.y];
  }

  // ---- text ----
  function pad(n, w) { var s = '' + n; while (s.length < w) s = '0' + s; return s; }
  function yearText(y) { return y >= 0 && y <= 9999 ? pad(y, 4) : (y < 0 ? '-' : '+') + pad(abs(y), 6); }
  function dateText(d) { return yearText(d.y) + '-' + pad(d.m, 2) + '-' + pad(d.d, 2); }
  function fraction(ns, precision) {  // ns: below a second
    if (precision === 0 || (precision === 'auto' && ns === 0)) return '';
    var s = pad(ns, 9), n = precision === 'auto' ? 9 : precision, r = '';
    if (precision === 'auto') while (s[n - 1] === '0') n--;
    for (var i = 0; i < n; i++) r += s[i];
    return '.' + r;
  }
  function timeText(t, precision) {
    var r = pad(t.h, 2) + ':' + pad(t.mi, 2);
    return precision === 'minute' ? r : r + ':' + pad(t.s, 2) + fraction(t.ms * 1000000 + t.us * 1000 + t.ns, precision);
  }
  function calText(cal, show) { return show === 'never' || (show === 'auto' && cal === 'iso8601') ? '' : show === 'critical' ? '[!u-ca=' + cal + ']' : '[u-ca=' + cal + ']'; }
  function offsetText(ns) {
    var a = babs(ns), s = Number(a / SEC), f = Number(a % SEC), r = (ns < 0n ? '-' : '+') + pad(floor(s / 3600), 2) + ':' + pad(floor(s / 60) % 60, 2);
    return s % 60 === 0 && f === 0 ? r : r + ':' + pad(s % 60, 2) + fraction(f, 'auto');
  }
  function offsetMinText(ns) { return offsetText(round(ns, MIN, 'halfExpand')); }

  var rxDate = /^([+-]\d{6}|\d{4})(?:-(\d\d)-(\d\d)|(\d\d)(\d\d))(?:[Tt ](\d\d)(?::(\d\d)(?::(\d\d)(?:[.,](\d{1,9}))?)?|(\d\d)(?:(\d\d)(?:[.,](\d{1,9}))?)?)?(?:([Zz])|([+-]\d\d(?::\d\d(?::\d\d(?:[.,]\d{1,9})?)?|\d\d(?:\d\d(?:[.,]\d{1,9})?)?)?))?)?((?:\[[^\]]*\])*)$/;
  var rxTime = /^([Tt])?(\d\d)(?::(\d\d)(?::(\d\d)(?:[.,](\d{1,9}))?)?|(\d\d)(?:(\d\d)(?:[.,](\d{1,9}))?)?)?([+-]\d\d(?::\d\d(?::\d\d(?:[.,]\d{1,9})?)?|\d\d(?:\d\d(?:[.,]\d{1,9})?)?)?)?((?:\[[^\]]*\])*)$/;
  var rxYM = /^([+-]\d{6}|\d{4})-?(\d\d)((?:\[[^\]]*\])*)$/, rxMD = /^(?:--)?(\d\d)-?(\d\d)((?:\[[^\]]*\])*)$/;
  var rxOffset = /^([+-])(\d\d)(?::(\d\d)(?::(\d\d)(?:[.,](\d{1,9}))?)?|(\d\d)(?:(\d\d)(?:[.,](\d{1,9}))?)?)?$/, rxOffsetMin = /^([+-])([01]\d|2[0-3])(?::?([0-5]\d))?$/;
  var rxZone = /^[A-Za-z._][A-Za-z0-9._+-]*(?:\/[A-Za-z._][A-Za-z0-9._+-]*)*$/, rxKey = /^(!?)([a-z_][a-z0-9_-]*)=([A-Za-z0-9]+(?:-[A-Za-z0-9]+)*)$/;
  function frac9(s) { if (s === undefined) return 0; while (s.length < 9) s += '0'; return +s; }
  // An offset in nanoseconds; undefined when S is none.
  function parseOffset(s) {
    var r = rx(rxOffset, s);
    if (r === null) return undefined;
    var h = +r[2], m = +(r[3] || r[6] || 0), sec = +(r[4] || r[7] || 0);
    if (h > 23 || m > 59 || sec > 59) return undefined;
    var n = BigInt(h * 3600 + m * 60 + sec) * SEC + BigInt(frac9(r[5] || r[8]));
    return r[1] === '-' ? -n : n;
  }
  // [time zone, calendar] of the brackets at the end of S; undefined: they are not well-formed.
  function annotations(s) {
    var out = [undefined, undefined], first = true, critical = false, calendars = 0, at = 0, i, one, r;
    while (at < s.length) {
      for (one = '', i = at + 1; s[i] !== ']'; i++) one += s[i];
      at = i + 1;
      r = rx(rxKey, one);
      if (r === null) {
        if (one[0] === '!') { for (i = 1, r = ''; i < one.length; i++) r += one[i]; one = r; }
        if (!first || (rx(rxZone, one) === null && rx(rxOffsetMin, one) === null)) return undefined;
        out[0] = one;
      } else if (r[2] === 'u-ca') {
        if (calendars++ === 0) out[1] = r[3];
        if (r[1]) critical = true;
      } else if (r[1]) {
        return undefined;
      }
      first = false;
    }
    return critical && calendars > 1 ? undefined : out;
  }
  function year(s) { return s === '-000000' ? undefined : +s; }
  function clock(h, m, s, f) {
    h = +h, m = +(m || 0), s = +(s || 0), f = frac9(f);
    if (h > 23 || m > 59 || s > 60) return undefined;
    return { h: h, mi: m, s: min(s, 59), ms: floor(f / 1000000), us: floor(f / 1000) % 1000, ns: f % 1000 };
  }
  // The date (with a time, an offset or Z, a zone) S writes: { y, m, d, time, z, offset, tz, cal }; undefined: none.
  function parseDT(s) {
    var r = rx(rxDate, s);
    if (r === null) return undefined;
    var y = year(r[1]), m = +(r[2] || r[4]), d = +(r[3] || r[5]), notes = annotations(r[15]), time;
    if (y === undefined || m < 1 || m > 12 || d < 1 || d > monthDays(y, m) || notes === undefined) return undefined;
    if (r[6] !== undefined && (time = clock(r[6], r[7] || r[10], r[8] || r[11], r[9] || r[12])) === undefined) return undefined;
    if (r[14] !== undefined && parseOffset(r[14]) === undefined) return undefined;
    return { y: y, m: m, d: d, time: time, z: r[13] !== undefined, offset: r[14], tz: notes[0], cal: notes[1] };
  }
  function parsePlain(s, what) {
    var r = parseDT(s);
    if (r === undefined || r.z) bad('Invalid ' + what + ': ' + s);
    return r;
  }
  function parseYM(s) {
    var r = rx(rxYM, s), y, m, notes;
    if (r === null || (y = year(r[1])) === undefined || (m = +r[2]) < 1 || m > 12 || (notes = annotations(r[3])) === undefined) return undefined;
    return { y: y, m: m, d: 1, cal: notes[1], tz: notes[0], short: true };
  }
  function parseMD(s) {
    var r = rx(rxMD, s), m, d, notes;
    if (r === null || (m = +r[1]) < 1 || m > 12 || (d = +r[2]) < 1 || d > monthDays(1972, m) || (notes = annotations(r[3])) === undefined) return undefined;
    return { y: undefined, m: m, d: d, cal: notes[1], tz: notes[0], short: true };
  }
  function parseTime(s) {
    var r = rx(rxTime, s), notes, t;
    if (r !== null && (notes = annotations(r[10])) !== undefined && (t = clock(r[2], r[3] || r[6], r[4] || r[7], r[5] || r[8])) !== undefined && (r[9] === undefined || parseOffset(r[9]) !== undefined)) {
      var bare = '';
      for (var i = 0; i < s.length && s[i] !== '['; i++) bare += s[i];
      if (r[1] !== undefined || (parseYM(bare) === undefined && parseMD(bare) === undefined)) return { time: t, cal: notes[1] };
    }
    r = parseDT(s);
    return r === undefined || r.z || r.time === undefined ? undefined : r;
  }

  // ---- calendars and time zones, by their identifiers ----
  function lower(s) { return String.prototype.toLowerCase.call(s); }
  function calendar(s) {
    var c = '';
    for (var i = 0; i < s.length; i++) { var u = s[i]; c += u >= 'A' && u <= 'Z' ? lower(u) : u; }
    if (c !== ISO && (c = cals().id(c)) === undefined) bad('Unknown calendar ' + s);
    return c;
  }
  function calIn(parsed) {
    var c = parsed.cal === undefined ? ISO : calendar(parsed.cal);
    if (parsed.short && c !== ISO) bad('Only a whole date can be in the calendar ' + c);
    return c;
  }
  function calendarArg(c) {
    if (c === undefined) return 'iso8601';
    if (typeof c !== 'string') throw new TypeError('A calendar is a string');
    return calendar(c);
  }
  function toCalendar(c) {
    if (isObj(c)) { var s = getD(c) || getDT(c) || getZ(c) || getYM(c) || getMD(c); if (s) return s.cal; }
    if (typeof c !== 'string') throw new TypeError('A calendar is a string');
    var r = parseDT(c) || parseTime(c) || parseYM(c) || parseMD(c);
    return r ? (r.cal === undefined ? ISO : calendar(r.cal)) : calendar(c);
  }
  function calendarOf(o) {
    var s = getD(o) || getDT(o) || getZ(o) || getYM(o) || getMD(o);
    if (s) return s.cal;
    var c = o.calendar;
    return c === undefined ? 'iso8601' : toCalendar(c);
  }
  function sameCal(a, b) { if (a !== b) bad('The calendars differ: ' + a + ' and ' + b); }
  function zone(s) {
    var r = rx(rxOffsetMin, s);
    if (r !== null) return r[1] + r[2] + ':' + (r[3] || '00') === '-00:00' ? '+00:00' : r[1] + r[2] + ':' + (r[3] || '00');
    var name = rx(rxZone, s) === null ? undefined : G.tzName(s);
    if (name === undefined) bad('Unknown time zone ' + s);
    return name;
  }
  function toZone(z) {
    if (isObj(z)) { var s = getZ(z); if (s) return s.tz; }
    if (typeof z !== 'string') throw new TypeError('A time zone is a string');
    if (rx(rxZone, z) !== null || rx(rxOffsetMin, z) !== null) return zone(z);
    var r = parseDT(z);
    if (r === undefined) bad('Invalid time zone ' + z);
    if (r.tz !== undefined) return zone(r.tz);
    if (r.z) return 'UTC';
    if (r.offset === undefined || rx(rxOffsetMin, r.offset) === null) bad('Invalid time zone ' + z);
    return zone(r.offset);
  }
  function fixed(tz) { return tz === 'UTC' ? 0n : tz[0] === '+' || tz[0] === '-' ? parseOffset(tz) : undefined; }
  function offsetAt(tz, ns) { var f = fixed(tz); return f !== undefined ? f : BigInt(G.tzOffset(tz, Number(fdiv(ns, SEC)))) * SEC; }
  function sameZone(a, b) { return a === b || (a[0] !== '+' && a[0] !== '-' && b[0] !== '+' && b[0] !== '-' && G.tzPrimary(a) === G.tzPrimary(b)); }
  function localAt(tz, ns, cal) { return withCal(fromUtc(ns + offsetAt(tz, ns)), cal); }
  // The instants at which the clocks of TZ show DT: none, one or two, in order.
  function possible(tz, dt) {
    var u = utc(dt), f = fixed(tz), r = [];
    if (f !== undefined) { checkDays(fromUtc(u - f)); return [checkNs(u - f)]; }
    var a = offsetAt(tz, u - DAY), b = offsetAt(tz, u + DAY);
    if (offsetAt(tz, u - a) === a) r[r.length] = checkNs(u - a);
    if (b !== a && offsetAt(tz, u - b) === b) r[r.length] = checkNs(u - b);
    if (r.length === 2 && r[1] < r[0]) r = [r[1], r[0]];
    return r;
  }
  function choose(list, tz, dt, how) {
    var n = list.length;
    if (n === 1) return list[0];
    if (how === 'reject') bad('The local time is ' + (n ? 'ambiguous' : 'skipped') + ' in ' + tz);
    if (n > 1) return list[how === 'later' ? n - 1 : 0];
    var u = utc(dt), before = checkNs(u - DAY), after = checkNs(u + DAY), shift = offsetAt(tz, after) - offsetAt(tz, before);
    list = possible(tz, fromUtc(how === 'earlier' ? u - shift : u + shift));
    return list[how === 'earlier' ? 0 : list.length - 1];
  }
  function epochOf(tz, dt, how) { return choose(possible(tz, dt), tz, dt, how); }
  function startOfDay(tz, d) {
    var dt = join(d, MIDNIGHT), list = possible(tz, dt);
    if (list.length) return list[0];
    return checkNs(BigInt(G.tzTransition(tz, Number(fdiv(utc(dt) - DAY, SEC)), true)) * SEC);  // midnight is skipped: the day starts at the turn
  }
  // InterpretISODateTimeOffset. TIME undefined: the start of the day; BEHAVIOUR: 'option', 'exact' (it was Z) or 'wall'.
  function interpret(d, time, behaviour, offset, tz, how, opt, minutes) {
    if (time === undefined) return startOfDay(tz, d);
    var dt = join(d, time);
    if (behaviour === 'wall' || (behaviour === 'option' && opt === 'ignore')) return epochOf(tz, dt, how);
    var u = utc(dt);
    if (behaviour === 'exact' || opt === 'use') { checkDays(fromUtc(u - offset)); return checkNs(u - offset); }
    checkDays(d);
    var list = possible(tz, dt);
    for (var i = 0; i < list.length; i++) {
      var o = u - list[i];
      if (o === offset || (minutes && round(o, MIN, 'halfExpand') === offset)) return list[i];
    }
    if (opt === 'reject') bad('The offset does not agree with the time zone ' + tz);
    return choose(list, tz, dt, how);
  }

  // ---- property bags ----
  function code(v) {
    v = toStr(v);
    var r = rx(/^M(\d\d)(L?)$/, v);
    if (r === null || (r[1] === '00' && !r[2])) bad('Invalid month code ' + v);
    return v;
  }
  function offsetField(v) { v = toStr(v); if (parseOffset(v) === undefined) bad('Invalid offset ' + v); return v; }
  var CONVERT = { __proto__: null, year: toInt, month: toPos, day: toPos, monthCode: code, offset: offsetField, timeZone: toZone, hour: toInt, minute: toInt, second: toInt, millisecond: toInt, microsecond: toInt, nanosecond: toInt, era: function (v) { return `${v}`; }, eraYear: toInt };
  // The fields NAMES (in alphabetical order) of O. PARTIAL: at least one must be there; else the time's default to 0.
  function read(o, names, partial, required) {
    var r = {}, any = false;
    for (var i = 0; i < names.length; i++) {
      var k = names[i], v = o[k];
      if (v !== undefined) { any = true; r[k] = CONVERT[k](v); }
      else if (k === required) throw new TypeError('The property ' + k + ' is required');
      else if (!partial && TIME.indexOf(k) >= 0) r[k] = 0;
    }
    if (partial && !any) throw new TypeError('No property that is known is there');
    return r;
  }
  var F_DATE = ['day', 'month', 'monthCode', 'year'], F_DT = ['day', 'hour', 'microsecond', 'millisecond', 'minute', 'month', 'monthCode', 'nanosecond', 'second', 'year'], F_YM = ['month', 'monthCode', 'year'],
      F_Z = ['day', 'hour', 'microsecond', 'millisecond', 'minute', 'month', 'monthCode', 'nanosecond', 'offset', 'second', 'timeZone', 'year'],
      F_ZWITH = ['day', 'hour', 'microsecond', 'millisecond', 'minute', 'month', 'monthCode', 'nanosecond', 'offset', 'second', 'year'];
  // NAMES with `era` and `eraYear`, for a calendar that has eras.
  function fieldsOf(names, cal) {
    if (cal === ISO || names[names.length - 1] !== 'year' || !cals().of[cal].eras) return names;
    var r = names[0] === 'day' ? ['day', 'era', 'eraYear'] : ['era', 'eraYear'];
    for (var i = r.length - 2; i < names.length; i++) r[r.length] = names[i];
    return r;
  }
  // The day of the fields F in CAL. MD: a month and day, for which the year may be missing (then undefined).
  function dayFrom(f, overflow, cal, day, md) {
    var C = cals().of[cal], era = C.eras && f.era !== undefined, y = f.year;
    if (C.eras && (f.era === undefined) !== (f.eraYear === undefined)) throw new TypeError('era and eraYear go together');
    if (y === undefined && !era && !(md && f.month === undefined)) throw new TypeError('The property year is required');
    if (day === undefined) throw new TypeError('The property day is required');
    if (f.month === undefined && f.monthCode === undefined) throw new TypeError('month or monthCode is required');
    if (era) {
      var n = cals().yearOf(C, f.era, f.eraYear);
      if (y !== undefined && y !== n) bad('year and eraYear disagree');
      y = n;
    }
    return y === undefined ? undefined : cals().day(C, y, f.month, f.monthCode, day, overflow);
  }
  function monthStart(d) { return isISO(d) ? { y: d.y, m: d.m, d: 1, cal: d.cal } : withCal(fromDays(daysOf(d) - view(d).d + 1), d.cal); }
  function withCal(d, cal) { d.cal = cal; return d; }
  function monthOf(f) {
    if (f.monthCode === undefined) { if (f.month === undefined) throw new TypeError('month or monthCode is required'); return f.month; }
    var c = f.monthCode, m = +(c[1] + c[2]);
    if (c.length > 3 || m > 12) bad('There is no month ' + c + ' in the ISO calendar');
    if (f.month !== undefined && f.month !== m) bad('month and monthCode disagree');
    return m;
  }
  function need(f, k) { if (f[k] === undefined) throw new TypeError('The property ' + k + ' is required'); }
  function dateFrom(f, overflow, cal) {
    if (cal !== ISO) return checkDate(fromDays(dayFrom(f, overflow, cal, f.day)));
    need(f, 'year'), need(f, 'day');
    var d = regulate(f.year, monthOf(f), f.day, overflow);
    return checkDate(d);
  }
  function ymFrom(f, overflow, cal) {
    if (cal === ISO) need(f, 'year');
    var d = cal === ISO ? regulate(f.year, monthOf(f), 1, overflow) : fromDays(dayFrom(f, overflow, cal, 1));
    if (!validYM(d)) bad('The month is out of range');
    return d;
  }
  function mdFrom(f, overflow, cal) {
    if (cal !== ISO) {
      var n = dayFrom(f, overflow, cal, f.day, true);
      if (n === undefined) return fromDays(cals().reference(cals().of[cal], f.monthCode, f.day, overflow));
      return mdOf(withCal(checkDate(fromDays(n)), cal), overflow);
    }
    need(f, 'day');
    var d = regulate(f.year === undefined ? 1972 : f.year, monthOf(f), f.day, overflow);
    return { y: 1972, m: d.m, d: d.d };
  }
  function mdOf(d, overflow) { return isISO(d) ? { y: 1972, m: d.m, d: d.d } : fromDays(cals().reference(calOf(d), view(d).code, view(d).d, overflow || 'constrain')); }
  function timeFrom(f, overflow) { return regulateTime(f.hour, f.minute, f.second, f.millisecond, f.microsecond, f.nanosecond, overflow); }
  function merge(base, over) {
    var r = {}, k;
    for (k in base) if (!((k === 'month' || k === 'monthCode') && (over.month !== undefined || over.monthCode !== undefined)) && !(k === 'year' && (over.era !== undefined || over.eraYear !== undefined))) r[k] = base[k];
    for (k in over) r[k] = over[k];
    return r;
  }
  function monthCodeOf(m) { return 'M' + pad(m, 2); }
  function dateFields(d) {
    if (!isISO(d)) { var c = view(d); return { year: c.y, monthCode: c.code, day: c.d }; }
    return { year: d.y, monthCode: monthCodeOf(d.m), day: d.d };
  }
  function timeFields(r, t) { r.hour = t.h, r.minute = t.mi, r.second = t.s, r.millisecond = t.ms, r.microsecond = t.us, r.nanosecond = t.ns; return r; }
  // What `with` takes: an object that is none of Temporal's and names no calendar or time zone.
  function likeArg(o) {
    if (!isObj(o)) throw new TypeError('with needs an object');
    if (getD(o) || getDT(o) || getZ(o) || getYM(o) || getMD(o) || getT(o)) throw new TypeError('with needs a plain object');
    if (o.calendar !== undefined) throw new TypeError('with takes no calendar');
    if (o.timeZone !== undefined) throw new TypeError('with takes no time zone');
    return o;
  }

  // ---- conversions of arguments ----
  function toDate(x, opts) {
    if (isObj(x)) {
      var s = getD(x) || getDT(x), z;
      if (!s && (z = getZ(x))) s = z.local;
      if (s) { overflowOf(options(opts)); return new PlainDate(s.y, s.m, s.d, z ? z.cal : s.cal); }
      var cal = calendarOf(x), f = read(x, fieldsOf(F_DATE, cal)), d = dateFrom(f, overflowOf(options(opts)), cal);
      return new PlainDate(d.y, d.m, d.d, cal);
    }
    if (typeof x !== 'string') throw new TypeError('A date is an object or a string');
    var r = parsePlain(x, 'date'), c = calIn(r);
    overflowOf(options(opts));
    return new PlainDate(r.y, r.m, r.d, c);
  }
  function makeTime(t) { return new PlainTime(t.h, t.mi, t.s, t.ms, t.us, t.ns); }
  function toTime(x, opts) {
    if (isObj(x)) {
      var s = getT(x) || getDT(x), z;
      if (!s && (z = getZ(x))) s = z.local;
      if (s) { overflowOf(options(opts)); return makeTime(s); }
      var f = read(x, TIME, true), full = timeFields({}, MIDNIGHT);
      return makeTime(timeFrom(merge(full, f), overflowOf(options(opts))));
    }
    if (typeof x !== 'string') throw new TypeError('A time is an object or a string');
    var r = parseTime(x);
    if (r === undefined) bad('Invalid time: ' + x);
    overflowOf(options(opts));
    return makeTime(r.time);
  }
  function timeOrMidnight(x) { return x === undefined ? MIDNIGHT : getT(toTime(x)); }
  function makeDT(d, cal) { return new PlainDateTime(d.y, d.m, d.d, d.h, d.mi, d.s, d.ms, d.us, d.ns, cal); }
  function toDT(x, opts) {
    if (isObj(x)) {
      var s = getDT(x), z = s ? undefined : getZ(x), d = s || z ? undefined : getD(x);
      if (s || z || d) { overflowOf(options(opts)); return s ? makeDT(s, s.cal) : z ? makeDT(z.local, z.cal) : makeDT(join(d, MIDNIGHT), d.cal); }
      var cal = calendarOf(x), f = read(x, fieldsOf(F_DT, cal)), o = overflowOf(options(opts)), date = dateFrom(f, o, cal);
      return makeDT(join(date, timeFrom(f, o)), cal);
    }
    if (typeof x !== 'string') throw new TypeError('A date and time are an object or a string');
    var r = parsePlain(x, 'date and time'), c = calIn(r);
    overflowOf(options(opts));
    return makeDT(join(r, r.time || MIDNIGHT), c);
  }
  function toYM(x, opts) {
    if (isObj(x)) {
      var s = getYM(x);
      if (s) { overflowOf(options(opts)); return new PlainYearMonth(s.y, s.m, s.cal, s.d); }
      var cal = calendarOf(x), f = read(x, fieldsOf(F_YM, cal)), d = ymFrom(f, overflowOf(options(opts)), cal);
      return new PlainYearMonth(d.y, d.m, cal, d.d);
    }
    if (typeof x !== 'string') throw new TypeError('A year and month are an object or a string');
    var r = parseYM(x) || parsePlain(x, 'year and month'), c = calIn(r);
    overflowOf(options(opts));
    if (c !== ISO) checkDate(r);
    r.cal = c, r = monthStart(r);
    return new PlainYearMonth(r.y, r.m, c, r.d);
  }
  function toMD(x, opts) {
    if (isObj(x)) {
      var s = getMD(x);
      if (s) { overflowOf(options(opts)); return new PlainMonthDay(s.m, s.d, s.cal, s.y); }
      var cal = calendarOf(x), f = read(x, fieldsOf(F_DATE, cal)), d = mdFrom(f, overflowOf(options(opts)), cal);
      return new PlainMonthDay(d.m, d.d, cal, d.y);
    }
    if (typeof x !== 'string') throw new TypeError('A month and day are an object or a string');
    var r = parseMD(x) || parsePlain(x, 'month and day'), c = calIn(r);
    overflowOf(options(opts));
    if (c !== ISO) checkDate(r);
    r = mdOf(withCal(r, c));
    return new PlainMonthDay(r.m, r.d, c, r.y);
  }
  function toInstant(x) {
    if (isObj(x)) { var s = getI(x) || getZ(x); if (s) return s.ns; }
    x = toStr(x);
    var r = parseDT(x);
    if (r === undefined || r.time === undefined || (!r.z && r.offset === undefined)) bad('Invalid instant: ' + x);
    var dt = join(r, r.time), n = utc(dt) - (r.z ? 0n : parseOffset(r.offset));
    checkDays(fromUtc(n));
    return checkNs(n);
  }
  function secondsIn(offset) { return offset.length > 6 || (offset.length > 5 && offset[3] !== ':'); }
  function toZDT(x, opts) {
    var o, how, opt, d, time, tz, cal, offset, behaviour = 'option', minutes = false;
    if (isObj(x)) {
      var s = getZ(x);
      if (s) {
        o = options(opts), option(o, 'disambiguation', DISAMB, 'compatible'), option(o, 'offset', OFFSET, 'reject'), overflowOf(o);
        return new ZonedDateTime(s.ns, s.tz, s.cal);
      }
      cal = calendarOf(x);
      var f = read(x, fieldsOf(F_Z, cal), false, 'timeZone');
      tz = f.timeZone, offset = f.offset;
      if (offset === undefined) behaviour = 'wall';
      o = options(opts), how = option(o, 'disambiguation', DISAMB, 'compatible'), opt = option(o, 'offset', OFFSET, 'reject');
      var over = overflowOf(o);
      d = dateFrom(f, over, cal), time = timeFrom(f, over);
    } else {
      if (typeof x !== 'string') throw new TypeError('A zoned date and time are an object or a string');
      d = parseDT(x);
      if (d === undefined || d.tz === undefined) bad('Invalid zoned date and time: ' + x);
      tz = zone(d.tz), offset = d.offset, time = d.time;
      if (d.z) behaviour = 'exact';
      else if (offset === undefined) behaviour = 'wall';
      else minutes = !secondsIn(offset);
      cal = calIn(d);
      o = options(opts), how = option(o, 'disambiguation', DISAMB, 'compatible'), opt = option(o, 'offset', OFFSET, 'reject'), overflowOf(o);
    }
    return new ZonedDateTime(interpret(d, time, behaviour, behaviour === 'option' ? parseOffset(offset) : 0n, tz, how, opt, minutes), tz, cal);
  }
  // relativeTo: [a PlainDate's slots] or [undefined, a ZonedDateTime's], or [].
  function relativeTo(o) {
    var x = o.relativeTo, d, time, tz, cal, offset, behaviour = 'option', minutes = false;
    if (x === undefined) return [];
    if (isObj(x)) {
      var s;
      if ((s = getZ(x))) return [undefined, s];
      if ((s = getD(x)) || (s = getDT(x))) return [getD(new PlainDate(s.y, s.m, s.d, s.cal))];
      cal = calendarOf(x);
      var f = read(x, fieldsOf(F_Z, cal));
      d = dateFrom(f, 'constrain', cal), time = timeFrom(f, 'constrain'), tz = f.timeZone, offset = f.offset;
      if (offset === undefined) behaviour = 'wall';
    } else {
      if (typeof x !== 'string') throw new TypeError('relativeTo is an object or a string');
      d = parseDT(x);
      if (d === undefined || (d.z && d.tz === undefined)) bad('Invalid relativeTo: ' + x);
      time = d.time, offset = d.offset;
      if (d.tz !== undefined) {
        tz = zone(d.tz);
        if (d.z) behaviour = 'exact';
        else if (offset === undefined) behaviour = 'wall';
        else minutes = !secondsIn(offset);
      }
      cal = calIn(d);
    }
    if (tz === undefined) return [getD(new PlainDate(d.y, d.m, d.d, cal))];
    return [undefined, getZ(new ZonedDateTime(interpret(d, time, behaviour, behaviour === 'option' ? parseOffset(offset) : 0n, tz, 'compatible', 'reject', minutes), tz, cal))];
  }

  // ---- durations: { years, ... } as their object has them, or inside { dd: the date part, t: the rest in nanoseconds } ----
  var rxDuration = /^([+-]?)P(?:(\d+)Y)?(?:(\d+)M)?(?:(\d+)W)?(?:(\d+)D)?(?:T(?:(\d+)(?:[.,](\d{1,9}))?H)?(?:(\d+)(?:[.,](\d{1,9}))?M)?(?:(\d+)(?:[.,](\d{1,9}))?S)?)?$/i;
  function parseDuration(s) {
    var r = rx(rxDuration, s), any = false, i;
    if (r !== null) for (i = 2; i < 12; i++) if (r[i] !== undefined) any = true;
    var last = s[s.length - 1];
    if (!any || last === 'T' || last === 't' || (r[7] !== undefined && (r[8] !== undefined || r[10] !== undefined)) || (r[9] !== undefined && r[10] !== undefined)) bad('Invalid duration: ' + s);
    var f = r[1] === '-' ? -1 : 1, n = function (k) { return r[k] === undefined ? 0 : +r[k] * f + 0; }, m = n(8), sec = n(10), rest;
    rest = r[7] !== undefined ? BigInt(frac9(r[7])) * 3600n : r[9] !== undefined ? BigInt(frac9(r[9])) * 60n : BigInt(frac9(r[11]));
    if (r[7] !== undefined) { m = Number(rest / MIN) * f + 0; rest %= MIN; }
    if (r[7] !== undefined || r[9] !== undefined) { sec = Number(rest / SEC) * f + 0; rest %= SEC; }
    rest = Number(rest);
    return new Duration(n(2), n(3), n(4), n(5), n(6), m, sec, floor(rest / 1000000) * f + 0, floor(rest / 1000) % 1000 * f + 0, rest % 1000 * f + 0);
  }
  function partialDuration(o) {
    if (!isObj(o)) throw new TypeError('A duration is an object or a string');
    var r = {}, any = false;
    for (var i = 0; i < 10; i++) { var v = o[DUR_SORTED[i]]; if (v !== undefined) { any = true; r[DUR_SORTED[i]] = toIntegral(v); } }
    if (!any) throw new TypeError('No property of a duration is there');
    return r;
  }
  function toDuration(x) {
    if (isObj(x)) {
      var s = getU(x), r = s || partialDuration(x);
      return getU(s ? x : new Duration(r.years, r.months, r.weeks, r.days, r.hours, r.minutes, r.seconds, r.milliseconds, r.microseconds, r.nanoseconds));
    }
    if (typeof x !== 'string') throw new TypeError('A duration is an object or a string');
    return getU(parseDuration(x));
  }
  function spanNs(d) { return BigInt(d.hours) * HOUR + BigInt(d.minutes) * MIN + BigInt(d.seconds) * SEC + BigInt(d.milliseconds) * MS + BigInt(d.microseconds) * US + BigInt(d.nanoseconds); }
  function signOf(d) { for (var i = 0; i < 10; i++) if (d[DUR[i]] !== 0) return d[DUR[i]] < 0 ? -1 : 1; return 0; }
  function largestOf(d) { for (var i = 0; i < 10; i++) if (d[DUR[i]] !== 0) return UNITS[i]; return 'nanosecond'; }
  function inner(d) { return { dd: dates(d.years, d.months, d.weeks, d.days), t: spanNs(d) }; }
  function inner24(d) { return { dd: dates(d.years, d.months, d.weeks, 0), t: spanNs(d) + BigInt(d.days) * DAY }; }
  function dateOnly(d) { return dates(d.years, d.months, d.weeks, Number(inner24(d).t / DAY)); }  // whole days of the time count
  function withDays(dd, days) { return dates(dd.years, dd.months, dd.weeks, days); }
  function flip(d) { return new Duration(-d.years, -d.months, -d.weeks, -d.days, -d.hours, -d.minutes, -d.seconds, -d.milliseconds, -d.microseconds, -d.nanoseconds); }
  function flipped(d) { return getU(flip(d)); }
  // The Duration of { dd, t }, its time in units up to LARGEST.
  function build(x, largest) {
    var neg = x.t < 0n, t = neg ? -x.t : x.t, r = [0, 0, 0, 0, 0, 0, 0], from = rank(largest) - 3;
    if (from < 0) from = 0;
    for (var i = from; i < 7; i++) {
      var len = LEN[UNITS[i + 3]];
      r[i] = Number(t / len);
      if (neg) r[i] = -r[i] + 0;
      t %= len;
    }
    return new Duration(x.dd.years, x.dd.months, x.dd.weeks, x.dd.days + r[0], r[1], r[2], r[3], r[4], r[5], r[6]);
  }
  function durationText(d, precision) {
    var sign = signOf(d), date = '', time = '', part = function (v, u) { return v === 0 ? '' : BigInt(abs(v)) + u; };
    date = part(d.years, 'Y') + part(d.months, 'M') + part(d.weeks, 'W') + part(d.days, 'D');
    time = part(d.hours, 'H') + part(d.minutes, 'M');
    var rest = babs(BigInt(d.seconds) * SEC + BigInt(d.milliseconds) * MS + BigInt(d.microseconds) * US + BigInt(d.nanoseconds));
    if (rest !== 0n || (date === '' && time === '') || precision !== 'auto') time += rest / SEC + fraction(Number(rest % SEC), precision) + 'S';
    return (sign < 0 ? '-' : '') + 'P' + date + (time === '' ? '' : 'T' + time);
  }
  // From DT1 to DT2: { dd, t }
  function diffDT(a, b, largest) {
    var t = timeNs(b) - timeNs(a), sign = sgn(t), to = b, unit = larger('day', largest);
    if (sign !== 0 && sign === cmpDate(a, b)) { to = addDays(b, sign); t -= BigInt(sign) * DAY; }
    var dd = dateUntil(a, to, unit);
    if (unit !== largest) { t += BigInt(dd.days) * DAY; dd = withDays(dd, 0); }
    return { dd: dd, t: t };
  }
  function diffZoned(n1, n2, tz, largest, cal) {
    if (n1 === n2) return { dd: ZERO, t: 0n };
    var a = localAt(tz, n1, cal), b = localAt(tz, n2), sign = n2 < n1 ? -1 : 1, days = 0, mid, t;
    if (cmpDate(a, b) === 0) return { dd: ZERO, t: n2 - n1 };
    if (sgn(timeNs(b) - timeNs(a)) === -sign) days++;
    for (var most = sign === 1 ? 2 : 1; days <= most; days++) {
      mid = addDays(b, -days * sign);
      t = n2 - epochOf(tz, join(mid, a), 'compatible');
      if (sgn(t) !== -sign) break;
    }
    return { dd: dateUntil(a, mid, larger(largest, 'day')), t: t };
  }
  // The window of INC units that DEST is in, from ORIGIN on. [r1, r2, start, end (date durations), their instants]
  function nudgeWindow(sign, x, origin, dt, tz, inc, unit, shift) {
    var dd = x.dd, r1, r2, start, end, step = inc * sign, whole = function (v) { return trunc(v / inc) * inc + 0; };
    if (unit === 'week') {
      var from = dateAdd(dt, dates(dd.years, dd.months, 0, 0), 'constrain'), to = addDays(from, dd.days);
      r1 = whole(dd.weeks + dateUntil(from, to, 'week').weeks);
    } else {
      r1 = whole(unit === 'year' ? dd.years : unit === 'month' ? dd.months : dd.days);
    }
    if (shift) r1 += step;
    r2 = r1 + step;
    var make = function (r) { return unit === 'year' ? dates(r, 0, 0, 0) : unit === 'month' ? dates(dd.years, r, 0, 0) : unit === 'week' ? dates(dd.years, dd.months, r, 0) : dates(dd.years, dd.months, dd.weeks, r); };
    start = make(r1), end = make(r2);
    var at = function (d) {
      if (!d.years && !d.months && !d.weeks && !d.days) return origin;
      var on = join(dateAdd(dt, d, 'constrain'), dt);
      return tz === undefined ? utc(on) : epochOf(tz, on, 'compatible');
    };
    return [r1, r2, start, end, at(start), at(end)];
  }
  // Each nudge gives { x: the duration rounded, at: the instant it ends, grew: whether a unit was completed }
  function nudgeCalendar(sign, x, origin, dest, dt, tz, inc, unit, mode) {
    var w = nudgeWindow(sign, x, origin, dt, tz, inc, unit, false), grew = false, out = function (w) { return sign > 0 ? !(w[4] <= dest && dest <= w[5]) : !(w[5] <= dest && dest <= w[4]); };
    if (out(w)) { w = nudgeWindow(sign, x, origin, dt, tz, inc, unit, true); grew = true; }
    var num = babs(dest - w[4]), den = babs(w[5] - w[4]);
    if (den === 0n) bad('The range is empty');
    var up = num === den || (num !== 0n && goesUp(mode, sign < 0, sgn(2n * num - den), abs(w[0] / inc) % 2 === 1));
    return { x: { dd: up ? w[3] : w[2], t: 0n }, at: up ? w[5] : w[4], grew: grew || up, total: ratio(BigInt(w[0]) * den + num * BigInt(inc * sign), den) };
  }
  function nudgeZonedTime(sign, x, dt, tz, inc, unit, mode) {
    var start = dateAdd(dt, x.dd, 'constrain'), end = addDays(start, sign), n1 = epochOf(tz, join(start, dt), 'compatible'), n2 = epochOf(tz, join(end, dt), 'compatible');
    var len = LEN[unit] * BigInt(inc), t = round(x.t, len, mode), beyond = t - (n2 - n1);
    if (sgn(beyond) !== -sign) { t = round(beyond, len, mode); return { x: { dd: withDays(x.dd, x.dd.days + sign), t: t }, at: n2 + t, grew: true }; }
    return { x: { dd: x.dd, t: t }, at: n1 + t, grew: false };
  }
  function nudgeTime(x, dest, largest, inc, unit, mode) {
    var t = x.t + BigInt(x.dd.days) * DAY, r = round(t, LEN[unit] * BigInt(inc), mode), before = t / DAY, after = r / DAY, days = 0, rest = r;
    if (isDate(largest)) { days = Number(after); rest = r - after * DAY; }
    return { x: { dd: withDays(x.dd, days), t: rest }, at: dest + r - t, grew: sgn(after - before) === sgn(t) };
  }
  function roundRelative(x, origin, dest, dt, tz, s) {
    var sign = (sgn(x.dd.years) || sgn(x.dd.months) || sgn(x.dd.weeks) || sgn(x.dd.days) || sgn(x.t)) < 0 ? -1 : 1, n;
    if (isCal(s.smallest) || (tz !== undefined && s.smallest === 'day')) n = nudgeCalendar(sign, x, origin, dest, dt, tz, s.inc, s.smallest, s.mode);
    else if (tz !== undefined) n = nudgeZonedTime(sign, x, dt, tz, s.inc, s.smallest, s.mode);
    else n = nudgeTime(x, dest, s.largest, s.inc, s.smallest, s.mode);
    x = n.x;
    if (!n.grew || s.smallest === 'week') return x;
    // a unit was completed: it may complete larger ones
    for (var i = rank(larger(s.smallest, 'day')) - 1, top = rank(s.largest); i >= top; i--) {
      if (i === 2 && s.largest !== 'week') continue;
      var d = x.dd, e = i === 0 ? dates(d.years + sign, 0, 0, 0) : i === 1 ? dates(d.years, d.months + sign, 0, 0) : dates(d.years, d.months, d.weeks + sign, 0);
      var on = join(dateAdd(dt, e, 'constrain'), dt), end = tz === undefined ? utc(on) : epochOf(tz, on, 'compatible');
      if (sgn(n.at - end) === -sign) break;
      x = { dd: e, t: 0n };
    }
    return x;
  }
  function totalRelative(x, origin, dest, dt, tz, unit) {
    if (!isCal(unit) && !(tz !== undefined && unit === 'day')) return ratio(x.t + BigInt(x.dd.days) * DAY, LEN[unit]);
    return nudgeCalendar((sgn(x.dd.years) || sgn(x.dd.months) || sgn(x.dd.weeks) || sgn(x.dd.days) || sgn(x.t)) < 0 ? -1 : 1, x, origin, dest, dt, tz, 1, unit, 'trunc').total;
  }
  function diffDTRounded(a, b, s) {
    if (cmpDT(a, b) === 0) return { dd: ZERO, t: 0n };
    checkDT(a), checkDT(b);
    var x = diffDT(a, b, s.largest);
    return s.smallest === 'nanosecond' && s.inc === 1 ? x : roundRelative(x, utc(a), utc(b), a, undefined, s);
  }
  function diffInstants(n1, n2, s) { return { dd: ZERO, t: round(n2 - n1, LEN[s.smallest] * BigInt(s.inc), s.mode) }; }
  function diffZonedRounded(n1, n2, tz, s, cal) {
    if (!isDate(s.largest)) return diffInstants(n1, n2, s);
    var x = diffZoned(n1, n2, tz, s.largest, cal);
    return s.smallest === 'nanosecond' && s.inc === 1 ? x : roundRelative(x, n1, n2, localAt(tz, n1, cal), tz, s);
  }
  function addZoned(ns, tz, x, overflow, cal) {
    var d = x.dd;
    if (!d.years && !d.months && !d.weeks && !d.days) return checkNs(ns + x.t);
    var dt = localAt(tz, ns, cal);
    return checkNs(epochOf(tz, checkDT(join(dateAdd(dt, d, overflow), dt)), 'compatible') + x.t);
  }
  function stringOptions(o) { return { digits: digitsOf(o), mode: modeOf(o, 'trunc'), smallest: unitOf(o, 'smallestUnit') }; }
  function timePrecision(p) { within(p.smallest, 4, 9); if (p.smallest === 'hour') bad('smallestUnit may not be hour'); return precisionOf(p.smallest, p.digits); }
  function roundTime(t, inc, unit, mode) { return addTime(MIDNIGHT, round(timeNs(t), LEN[unit] * BigInt(inc), mode)); }  // [time, days]
  function roundDT(dt, inc, unit, mode) { var r = roundTime(dt, inc, unit, mode); return join(addDays(dt, r[1]), r[0]); }
  // round's options, for units FROM on
  function roundOptions(arg, from) {
    var o = unitArg(arg, 'smallestUnit'), inc = incOf(o), mode = modeOf(o, 'halfExpand'), unit = unitOf(o, 'smallestUnit', true);
    within(unit, from, 9);
    return { inc: inc, mode: mode, unit: unit };
  }
  function noValue() { throw new TypeError('Compare Temporal objects with their compare or equals: they have no primitive value'); }

  // ---- the classes; get? gives an object's slots, or undefined ----
  var getI, getZ, getD, getT, getDT, getYM, getMD, getU;
  class Duration {
    #v;
    static { getU = (o) => #v in o ? o.#v : undefined; }
    constructor(years = undefined, months = undefined, weeks = undefined, days = undefined, hours = undefined, minutes = undefined, seconds = undefined, milliseconds = undefined, microseconds = undefined, nanoseconds = undefined) {
      var n = (v) => v === undefined ? 0 : toIntegral(v);
      var v = { years: n(years), months: n(months), weeks: n(weeks), days: n(days), hours: n(hours), minutes: n(minutes), seconds: n(seconds), milliseconds: n(milliseconds), microseconds: n(microseconds), nanoseconds: n(nanoseconds) };
      var sign = signOf(v);
      for (var i = 0; i < 10; i++) if (sgn(v[DUR[i]]) === -sign && sign !== 0) bad('A Duration\'s fields have one sign');
      if (abs(v.years) >= 4294967296 || abs(v.months) >= 4294967296 || abs(v.weeks) >= 4294967296 || babs(spanNs(v) + BigInt(v.days) * DAY) >= MAX_SPAN) bad('The duration is out of range');
      this.#v = v;
    }
    get years() { return this.#v.years; }
    get months() { return this.#v.months; }
    get weeks() { return this.#v.weeks; }
    get days() { return this.#v.days; }
    get hours() { return this.#v.hours; }
    get minutes() { return this.#v.minutes; }
    get seconds() { return this.#v.seconds; }
    get milliseconds() { return this.#v.milliseconds; }
    get microseconds() { return this.#v.microseconds; }
    get nanoseconds() { return this.#v.nanoseconds; }
    get sign() { return signOf(this.#v); }
    get blank() { return signOf(this.#v) === 0; }
    static from(item) { var r = toDuration(item); return new Duration(r.years, r.months, r.weeks, r.days, r.hours, r.minutes, r.seconds, r.milliseconds, r.microseconds, r.nanoseconds); }
    static compare(one, two, options_ = undefined) {
      var a = toDuration(one), b = toDuration(two), rel = relativeTo(options(options_)), same = true;
      for (var i = 0; i < 10; i++) if (a[DUR[i]] !== b[DUR[i]]) same = false;
      if (same) return 0;
      var la = largestOf(a), lb = largestOf(b), z = rel[1];
      if (z && (isDate(la) || isDate(lb))) return sgn(addZoned(z.ns, z.tz, inner(a), 'constrain', z.cal) - addZoned(z.ns, z.tz, inner(b), 'constrain', z.cal));
      var days = function (d) {
        if (!isCal(la) && !isCal(lb)) return d.days;
        if (!rel[0]) bad('relativeTo is needed to compare years, months or weeks');
        return daysOf(dateAdd(rel[0], dates(d.years, d.months, d.weeks, 0), 'constrain')) - daysOf(rel[0]) + d.days;
      }, da = days(a), db = days(b);
      da = BigInt(da) * DAY + spanNs(a), db = BigInt(db) * DAY + spanNs(b);
      if (babs(da) >= MAX_SPAN || babs(db) >= MAX_SPAN) bad('The duration is out of range');
      return sgn(da - db);
    }
    with(like) {
      var v = this.#v, o = partialDuration(like), r = merge(v, o);
      return new Duration(r.years, r.months, r.weeks, r.days, r.hours, r.minutes, r.seconds, r.milliseconds, r.microseconds, r.nanoseconds);
    }
    negated() { return flip(this.#v); }
    abs() { var v = this.#v; return signOf(v) < 0 ? flip(v) : Duration.from(this); }
    add(other) { return addDurations(this.#v, toDuration(other)); }
    subtract(other) { return addDurations(this.#v, flipped(toDuration(other))); }
    round(roundTo) {
      var v = this.#v, o = unitArg(roundTo, 'smallestUnit'), largest = unitOf(o, 'largestUnit'), rel = relativeTo(o), inc = incOf(o), mode = modeOf(o, 'halfExpand'), smallest = unitOf(o, 'smallestUnit');
      within(smallest, 0, 9);
      if (smallest === undefined && largest === undefined) bad('smallestUnit or largestUnit is needed');
      if (smallest === undefined) smallest = 'nanosecond';
      var now = largestOf(v);
      if (largest === undefined || largest === 'auto') largest = larger(now, smallest);
      if (larger(largest, smallest) !== largest) bad('smallestUnit is larger than largestUnit');
      var max = maxInc(smallest), s = { largest: largest, smallest: smallest, inc: inc, mode: mode };
      if (max !== undefined) checkInc(inc, max, false);
      if (inc > 1 && largest !== smallest && isDate(smallest)) bad('Dates are rounded to one unit unless it is the only one');
      if (rel[1]) {
        var z = rel[1], x = diffZonedRounded(z.ns, addZoned(z.ns, z.tz, inner(v), 'constrain', z.cal), z.tz, s, z.cal);
        return build(x, isDate(largest) ? 'hour' : largest);
      }
      if (rel[0]) {
        var i = inner24(v), t = addTime(MIDNIGHT, i.t), start = join(rel[0], MIDNIGHT);
        return build(diffDTRounded(start, join(dateAdd(rel[0], withDays(i.dd, t[1]), 'constrain'), t[0]), s), largest);
      }
      if (isCal(now) || isCal(largest)) bad('relativeTo is needed for years, months or weeks');
      return build({ dd: ZERO, t: round(inner24(v).t, LEN[smallest] * BigInt(inc), mode) }, largest);
    }
    total(totalOf) {
      var v = this.#v, o = unitArg(totalOf, 'unit'), rel = relativeTo(o), unit = unitOf(o, 'unit', true);
      within(unit, 0, 9);
      if (rel[1]) {
        var z = rel[1], to = addZoned(z.ns, z.tz, inner(v), 'constrain', z.cal);
        if (!isDate(unit)) return ratio(to - z.ns, LEN[unit]);
        return totalRelative(diffZoned(z.ns, to, z.tz, unit, z.cal), z.ns, to, localAt(z.tz, z.ns, z.cal), z.tz, unit);
      }
      if (rel[0]) {
        var i = inner24(v), t = addTime(MIDNIGHT, i.t), a = join(rel[0], MIDNIGHT), b = join(dateAdd(rel[0], withDays(i.dd, t[1]), 'constrain'), t[0]);
        if (cmpDT(a, b) === 0) return 0;
        checkDT(a), checkDT(b);
        return totalRelative(diffDT(a, b, unit), utc(a), utc(b), a, undefined, unit);
      }
      if (isCal(largestOf(v)) || isCal(unit)) bad('relativeTo is needed for years, months or weeks');
      return ratio(inner24(v).t, LEN[unit]);
    }
    toString(options_ = undefined) {
      var v = this.#v, p = stringOptions(options(options_));
      within(p.smallest, 4, 9);
      if (p.smallest === 'hour' || p.smallest === 'minute') bad('smallestUnit may not be ' + p.smallest);
      p = [precisionOf(p.smallest, p.digits), p.mode];
      if (p[0][1] === 'nanosecond' && p[0][2] === 1) return durationText(v, p[0][0]);
      return durationText(getU(build({ dd: inner(v).dd, t: round(spanNs(v), LEN[p[0][1]] * BigInt(p[0][2]), p[1]) }, larger(largestOf(v), 'second'))), p[0][0]);
    }
    toJSON() { return durationText(this.#v, 'auto'); }
    toLocaleString(locales = undefined, options_ = undefined) { return durationText(this.#v, 'auto'); }
    valueOf() { noValue(); }
  }
  function addDurations(a, b) {
    var largest = larger(largestOf(a), largestOf(b));
    if (isCal(largest)) bad('Years, months and weeks are added to a date');
    return build({ dd: ZERO, t: inner24(a).t + inner24(b).t }, largest);
  }

  class Instant {
    #v;
    static { getI = (o) => #v in o ? o.#v : undefined; }
    constructor(epochNanoseconds) { this.#v = { ns: checkNs(G.toBigInt(epochNanoseconds)) }; }
    static from(item) { return new Instant(toInstant(item)); }
    static fromEpochMilliseconds(epochMilliseconds) { return new Instant(BigInt(+epochMilliseconds) * MS); }
    static fromEpochNanoseconds(epochNanoseconds) { return new Instant(G.toBigInt(epochNanoseconds)); }
    static compare(one, two) { var a = toInstant(one); return sgn(a - toInstant(two)); }
    get epochMilliseconds() { return Number(fdiv(this.#v.ns, MS)); }
    get epochNanoseconds() { return this.#v.ns; }
    add(duration) { return new Instant(this.#v.ns + instantSpan(duration)); }
    subtract(duration) { return new Instant(this.#v.ns - instantSpan(duration)); }
    until(other, options_ = undefined) { return instantDiff(false, this.#v.ns, other, options_); }
    since(other, options_ = undefined) { return instantDiff(true, this.#v.ns, other, options_); }
    round(roundTo) {
      var ns = this.#v.ns, o = roundOptions(roundTo, 4);
      checkInc(o.inc, Number(DAY / LEN[o.unit]), true);
      return new Instant(roundPos(ns, LEN[o.unit] * BigInt(o.inc), o.mode));
    }
    equals(other) { var ns = this.#v.ns; return ns === toInstant(other); }
    toString(options_ = undefined) {
      var ns = this.#v.ns, o = options(options_), so = stringOptions(o), tz = o.timeZone, p = timePrecision(so);
      if (tz !== undefined) tz = toZone(tz);
      return instantText(checkNs(roundPos(ns, LEN[p[1]] * BigInt(p[2]), so.mode)), tz, p[0]);
    }
    toJSON() { return instantText(this.#v.ns, undefined, 'auto'); }
    toLocaleString(locales = undefined, options_ = undefined) { return instantText(this.#v.ns, undefined, 'auto'); }
    valueOf() { noValue(); }
    toZonedDateTimeISO(timeZone) { var ns = this.#v.ns; return new ZonedDateTime(ns, toZone(timeZone), 'iso8601'); }
  }
  function instantText(ns, tz, precision) {
    var dt = localAt(tz === undefined ? 'UTC' : tz, ns);
    return dateText(dt) + 'T' + timeText(dt, precision) + (tz === undefined ? 'Z' : offsetMinText(offsetAt(tz, ns)));
  }
  function instantSpan(duration) {
    var d = toDuration(duration);
    if (isDate(largestOf(d))) bad('An instant takes no days, weeks, months or years');
    return spanNs(d);
  }
  function instantDiff(since, ns, other, opts) {
    var to = toInstant(other), s = differenceSettings(since, options(opts), 4, 9, [], 'nanosecond', 'second'), r = build(diffInstants(ns, to, s), s.largest);
    return since ? flip(getU(r)) : r;
  }

  class PlainDate {
    #v;
    static { getD = (o) => #v in o ? o.#v : undefined; }
    constructor(isoYear, isoMonth, isoDay, calendar = undefined) {
      var y = toInt(isoYear), m = toInt(isoMonth), d = toInt(isoDay), c = calendarArg(calendar);
      this.#v = checkDate(regulate(y, m, d, 'reject'));
      this.#v.cal = c;
    }
    static from(item, options_ = undefined) { return toDate(item, options_); }
    static compare(one, two) { var a = getD(toDate(one)); return cmpDate(a, getD(toDate(two))); }
    toPlainYearMonth() { var v = monthStart(this.#v); return new PlainYearMonth(v.y, v.m, v.cal, v.d); }
    toPlainMonthDay() { var v = this.#v, r = mdOf(v); return new PlainMonthDay(r.m, r.d, v.cal, r.y); }
    add(duration, options_ = undefined) { return dateAddTo(this.#v, toDuration(duration), options_); }
    subtract(duration, options_ = undefined) { return dateAddTo(this.#v, flipped(toDuration(duration)), options_); }
    with(like, options_ = undefined) {
      var v = this.#v, f = merge(dateFields(v), read(likeArg(like), fieldsOf(F_DATE, v.cal), true)), d = dateFrom(f, overflowOf(options(options_)), v.cal);
      return new PlainDate(d.y, d.m, d.d, v.cal);
    }
    withCalendar(calendar) { var v = this.#v; return new PlainDate(v.y, v.m, v.d, toCalendar(calendar)); }
    until(other, options_ = undefined) { return dateDiff(false, this.#v, other, options_); }
    since(other, options_ = undefined) { return dateDiff(true, this.#v, other, options_); }
    equals(other) { var v = this.#v, o = getD(toDate(other)); return cmpDate(v, o) === 0 && v.cal === o.cal; }
    toPlainDateTime(time = undefined) { var v = this.#v; return makeDT(join(v, timeOrMidnight(time)), v.cal); }
    toZonedDateTime(item) {
      var v = this.#v, tz, time;
      if (isObj(item)) {
        var z = item.timeZone;
        if (z === undefined) tz = toZone(item);
        else { tz = toZone(z); time = item.plainTime; }
      } else {
        tz = toZone(item);
      }
      if (time === undefined) return new ZonedDateTime(startOfDay(tz, v), tz, v.cal);
      return new ZonedDateTime(epochOf(tz, checkDT(join(v, getT(toTime(time)))), 'compatible'), tz, v.cal);
    }
    toString(options_ = undefined) { var v = this.#v, show = option(options(options_), 'calendarName', SHOWCAL, 'auto'); return dateText(v) + calText(v.cal, show); }
    toJSON() { var v = this.#v; return dateText(v) + calText(v.cal, 'auto'); }
    toLocaleString(locales = undefined, options_ = undefined) { var v = this.#v; return dateText(v) + calText(v.cal, 'auto'); }
    valueOf() { noValue(); }
  }
  function dateAddTo(v, d, opts) {
    var overflow = overflowOf(options(opts)), r = dateAdd(v, dateOnly(d), overflow);
    return new PlainDate(r.y, r.m, r.d, v.cal);
  }
  function dateDiff(since, v, other, opts) {
    var o = getD(toDate(other));
    sameCal(v.cal, o.cal);
    var s = differenceSettings(since, options(opts), 0, 3, [], 'day', 'day');
    if (cmpDate(v, o) === 0) return new Duration();
    var x = { dd: dateUntil(v, o, s.largest), t: 0n };
    if (s.smallest !== 'day' || s.inc !== 1) x = roundRelative(x, utc(join(v, MIDNIGHT)), utc(join(o, MIDNIGHT)), join(v, MIDNIGHT), undefined, s);
    var r = build(x, 'day');
    return since ? flip(getU(r)) : r;
  }

  class PlainTime {
    #v;
    static { getT = (o) => #v in o ? o.#v : undefined; }
    constructor(hour = undefined, minute = undefined, second = undefined, millisecond = undefined, microsecond = undefined, nanosecond = undefined) {
      var n = (v) => v === undefined ? 0 : toInt(v);
      this.#v = regulateTime(n(hour), n(minute), n(second), n(millisecond), n(microsecond), n(nanosecond), 'reject');
    }
    static from(item, options_ = undefined) { return toTime(item, options_); }
    static compare(one, two) { var a = getT(toTime(one)); return sgn(timeNs(a) - timeNs(getT(toTime(two)))); }
    add(duration) { return makeTime(addTime(this.#v, spanNs(toDuration(duration)))[0]); }
    subtract(duration) { return makeTime(addTime(this.#v, -spanNs(toDuration(duration)))[0]); }
    with(like, options_ = undefined) {
      var v = this.#v, f = merge(timeFields({}, v), read(likeArg(like), TIME, true));
      return makeTime(timeFrom(f, overflowOf(options(options_))));
    }
    until(other, options_ = undefined) { return timeDiff(false, this.#v, other, options_); }
    since(other, options_ = undefined) { return timeDiff(true, this.#v, other, options_); }
    round(roundTo) { var v = this.#v, o = roundOptions(roundTo, 4); checkInc(o.inc, maxInc(o.unit), false); return makeTime(roundTime(v, o.inc, o.unit, o.mode)[0]); }
    equals(other) { var v = this.#v; return timeNs(v) === timeNs(getT(toTime(other))); }
    toString(options_ = undefined) { var v = this.#v, o = stringOptions(options(options_)), p = timePrecision(o); return timeText(roundTime(v, p[2], p[1], o.mode)[0], p[0]); }
    toJSON() { return timeText(this.#v, 'auto'); }
    toLocaleString(locales = undefined, options_ = undefined) { return timeText(this.#v, 'auto'); }
    valueOf() { noValue(); }
  }
  function timeDiff(since, v, other, opts) {
    var o = getT(toTime(other)), s = differenceSettings(since, options(opts), 4, 9, [], 'nanosecond', 'hour'), r = build(diffInstants(timeNs(v), timeNs(o), s), s.largest);
    return since ? flip(getU(r)) : r;
  }

  class PlainDateTime {
    #v;
    static { getDT = (o) => #v in o ? o.#v : undefined; }
    constructor(isoYear, isoMonth, isoDay, hour = undefined, minute = undefined, second = undefined, millisecond = undefined, microsecond = undefined, nanosecond = undefined, calendar = undefined) {
      var n = (v) => v === undefined ? 0 : toInt(v);
      var y = toInt(isoYear), m = toInt(isoMonth), d = toInt(isoDay), h = n(hour), mi = n(minute), s = n(second), ms = n(millisecond), us = n(microsecond), ns = n(nanosecond), c = calendarArg(calendar);
      this.#v = checkDT(join(regulate(y, m, d, 'reject'), regulateTime(h, mi, s, ms, us, ns, 'reject')));
      this.#v.cal = c;
    }
    static from(item, options_ = undefined) { return toDT(item, options_); }
    static compare(one, two) { var a = getDT(toDT(one)); return cmpDT(a, getDT(toDT(two))); }
    with(like, options_ = undefined) {
      var v = this.#v, f = merge(timeFields(dateFields(v), v), read(likeArg(like), fieldsOf(F_DT, v.cal), true)), o = overflowOf(options(options_)), d = dateFrom(f, o, v.cal);
      return makeDT(join(d, timeFrom(f, o)), v.cal);
    }
    withPlainTime(plainTime = undefined) { var v = this.#v; return makeDT(join(v, timeOrMidnight(plainTime)), v.cal); }
    withCalendar(calendar) { var v = this.#v; return makeDT(v, toCalendar(calendar)); }
    add(duration, options_ = undefined) { return dtAddTo(this.#v, toDuration(duration), options_); }
    subtract(duration, options_ = undefined) { return dtAddTo(this.#v, flipped(toDuration(duration)), options_); }
    until(other, options_ = undefined) { return dtDiff(false, this.#v, other, options_); }
    since(other, options_ = undefined) { return dtDiff(true, this.#v, other, options_); }
    round(roundTo) {
      var v = this.#v, o = roundOptions(roundTo, 3);
      if (o.unit === 'day') checkInc(o.inc, 1, true); else checkInc(o.inc, maxInc(o.unit), false);
      return makeDT(roundDT(v, o.inc, o.unit, o.mode), v.cal);
    }
    equals(other) { var v = this.#v, o = getDT(toDT(other)); return cmpDT(v, o) === 0 && v.cal === o.cal; }
    toString(options_ = undefined) {
      var v = this.#v, o = options(options_), show = option(o, 'calendarName', SHOWCAL, 'auto'), so = stringOptions(o), p = timePrecision(so), r = checkDT(roundDT(v, p[2], p[1], so.mode));
      return dateText(r) + 'T' + timeText(r, p[0]) + calText(v.cal, show);
    }
    toJSON() { return dtText(this.#v); }
    toLocaleString(locales = undefined, options_ = undefined) { return dtText(this.#v); }
    valueOf() { noValue(); }
    toZonedDateTime(timeZone, options_ = undefined) {
      var v = this.#v, tz = toZone(timeZone), how = option(options(options_), 'disambiguation', DISAMB, 'compatible');
      return new ZonedDateTime(epochOf(tz, v, how), tz, v.cal);
    }
    toPlainDate() { var v = this.#v; return new PlainDate(v.y, v.m, v.d, v.cal); }
    toPlainTime() { return makeTime(this.#v); }
  }
  function dtText(v) { return dateText(v) + 'T' + timeText(v, 'auto') + calText(v.cal, 'auto'); }
  function dtAddTo(v, d, opts) {
    var overflow = overflowOf(options(opts)), x = inner24(d), t = addTime(v, x.t);
    return makeDT(join(dateAdd(v, withDays(x.dd, t[1]), overflow), t[0]), v.cal);
  }
  function dtDiff(since, v, other, opts) {
    var o = getDT(toDT(other));
    sameCal(v.cal, o.cal);
    var s = differenceSettings(since, options(opts), 0, 9, [], 'nanosecond', 'day');
    if (cmpDT(v, o) === 0) return new Duration();
    var r = build(diffDTRounded(v, o, s), s.largest);
    return since ? flip(getU(r)) : r;
  }

  class PlainYearMonth {
    #v;
    static { getYM = (o) => #v in o ? o.#v : undefined; }
    constructor(isoYear, isoMonth, calendar = undefined, referenceISODay = undefined) {
      var y = toInt(isoYear), m = toInt(isoMonth), c = calendarArg(calendar), d = referenceISODay === undefined ? 1 : toInt(referenceISODay);
      this.#v = regulate(y, m, d, 'reject');
      if (!validYM(this.#v)) bad('The month is out of range');
      this.#v.cal = c;
    }
    static from(item, options_ = undefined) { return toYM(item, options_); }
    static compare(one, two) { var a = getYM(toYM(one)); return cmpDate(a, getYM(toYM(two))); }
    with(like, options_ = undefined) {
      var v = this.#v, f = merge(ymFields(v), read(likeArg(like), fieldsOf(F_YM, v.cal), true)), d = ymFrom(f, overflowOf(options(options_)), v.cal);
      return new PlainYearMonth(d.y, d.m, v.cal, d.d);
    }
    add(duration, options_ = undefined) { return ymAddTo(this.#v, toDuration(duration), options_); }
    subtract(duration, options_ = undefined) { return ymAddTo(this.#v, flipped(toDuration(duration)), options_); }
    until(other, options_ = undefined) { return ymDiff(false, this.#v, other, options_); }
    since(other, options_ = undefined) { return ymDiff(true, this.#v, other, options_); }
    equals(other) { var v = this.#v, o = getYM(toYM(other)); return cmpDate(v, o) === 0 && v.cal === o.cal; }
    toString(options_ = undefined) { var v = this.#v; return ymText(v, option(options(options_), 'calendarName', SHOWCAL, 'auto')); }
    toJSON() { return ymText(this.#v, 'auto'); }
    toLocaleString(locales = undefined, options_ = undefined) { return ymText(this.#v, 'auto'); }
    valueOf() { noValue(); }
    toPlainDate(item) {
      var v = this.#v;
      if (!isObj(item)) throw new TypeError('toPlainDate needs an object with a day');
      var f = read(item, ['day'], true), d = dateFrom(merge(ymFields(v), f), 'constrain', v.cal);
      return new PlainDate(d.y, d.m, d.d, v.cal);
    }
  }
  function ymFields(v) { var f = dateFields(v); delete f.day; return f; }
  function ymText(v, show) { return yearText(v.y) + '-' + pad(v.m, 2) + (show === 'always' || show === 'critical' || v.cal !== 'iso8601' ? '-' + pad(v.d, 2) : '') + calText(v.cal, show); }
  function ymAddTo(v, d, opts) {
    var overflow = overflowOf(options(opts));
    if (d.weeks || d.days || spanNs(d) !== 0n) bad('A PlainYearMonth takes years and months only');
    var r = dateAdd(checkDate(monthStart(v)), dates(d.years, d.months, 0, 0), overflow);
    return new PlainYearMonth(r.y, r.m, v.cal, r.d);
  }
  function ymDiff(since, v, other, opts) {
    var o = getYM(toYM(other));
    sameCal(v.cal, o.cal);
    var s = differenceSettings(since, options(opts), 0, 3, ['week', 'day'], 'month', 'year');
    if (cmpDate(v, o) === 0) return new Duration();
    var a = checkDate(monthStart(v)), b = checkDate(monthStart(o)), x = { dd: dateUntil(a, b, s.largest), t: 0n };
    if (s.smallest !== 'month' || s.inc !== 1) x = roundRelative(x, utc(join(a, MIDNIGHT)), utc(join(b, MIDNIGHT)), join(a, MIDNIGHT), undefined, s);
    var r = build(x, 'day');
    return since ? flip(getU(r)) : r;
  }

  class PlainMonthDay {
    #v;
    static { getMD = (o) => #v in o ? o.#v : undefined; }
    constructor(isoMonth, isoDay, calendar = undefined, referenceISOYear = undefined) {
      var m = toInt(isoMonth), d = toInt(isoDay), c = calendarArg(calendar), y = referenceISOYear === undefined ? 1972 : toInt(referenceISOYear);
      this.#v = checkDate(regulate(y, m, d, 'reject'));
      this.#v.cal = c;
    }
    static from(item, options_ = undefined) { return toMD(item, options_); }
    with(like, options_ = undefined) {
      var v = this.#v, f = merge(mdFields(v), read(likeArg(like), fieldsOf(F_DATE, v.cal), true)), d = mdFrom(f, overflowOf(options(options_)), v.cal);
      return new PlainMonthDay(d.m, d.d, v.cal, d.y);
    }
    equals(other) { var v = this.#v, o = getMD(toMD(other)); return cmpDate(v, o) === 0 && v.cal === o.cal; }
    toString(options_ = undefined) { var v = this.#v; return mdText(v, option(options(options_), 'calendarName', SHOWCAL, 'auto')); }
    toJSON() { return mdText(this.#v, 'auto'); }
    toLocaleString(locales = undefined, options_ = undefined) { return mdText(this.#v, 'auto'); }
    valueOf() { noValue(); }
    toPlainDate(item) {
      var v = this.#v;
      if (!isObj(item)) throw new TypeError('toPlainDate needs an object with a year');
      var f = read(item, fieldsOf(['year'], v.cal), true), d = dateFrom(merge(mdFields(v), f), 'constrain', v.cal);
      return new PlainDate(d.y, d.m, d.d, v.cal);
    }
  }
  function mdFields(v) { var f = dateFields(v); delete f.year; return f; }
  function mdText(v, show) { return (show === 'always' || show === 'critical' || v.cal !== 'iso8601' ? yearText(v.y) + '-' : '') + pad(v.m, 2) + '-' + pad(v.d, 2) + calText(v.cal, show); }

  class ZonedDateTime {
    #v;
    static { getZ = (o) => { if (!(#v in o)) return undefined; var v = o.#v; if (v.local === undefined) v.local = localAt(v.tz, v.ns, v.cal); return v; }; }
    constructor(epochNanoseconds, timeZone, calendar = undefined) {
      var ns = checkNs(G.toBigInt(epochNanoseconds));
      if (typeof timeZone !== 'string') throw new TypeError('A time zone is a string');
      var tz = zone(timeZone);
      this.#v = { ns: ns, tz: tz, cal: calendarArg(calendar), local: undefined };
    }
    static from(item, options_ = undefined) { return toZDT(item, options_); }
    static compare(one, two) { var a = getZ(toZDT(one)); return sgn(a.ns - getZ(toZDT(two)).ns); }
    get timeZoneId() { return this.#v.tz; }
    get epochMilliseconds() { return Number(fdiv(this.#v.ns, MS)); }
    get epochNanoseconds() { return this.#v.ns; }
    get offsetNanoseconds() { var v = this.#v; return Number(offsetAt(v.tz, v.ns)); }
    get offset() { var v = this.#v; return offsetText(offsetAt(v.tz, v.ns)); }
    get hoursInDay() { this.#v; var v = getZ(this); return ratio(startOfDay(v.tz, addDays(v.local, 1)) - startOfDay(v.tz, v.local), HOUR); }
    with(like, options_ = undefined) {
      this.#v;
      var v = getZ(this), base = timeFields(dateFields(v.local), v.local);
      base.offset = offsetText(offsetAt(v.tz, v.ns));
      var f = merge(base, read(likeArg(like), fieldsOf(F_ZWITH, v.cal), true)), o = options(options_), how = option(o, 'disambiguation', DISAMB, 'compatible'), opt = option(o, 'offset', OFFSET, 'prefer'), over = overflowOf(o);
      var d = dateFrom(f, over, v.cal);
      return new ZonedDateTime(interpret(d, timeFrom(f, over), 'option', parseOffset(f.offset), v.tz, how, opt, false), v.tz, v.cal);
    }
    withPlainTime(plainTime = undefined) {
      this.#v;
      var v = getZ(this);
      return new ZonedDateTime(plainTime === undefined ? startOfDay(v.tz, v.local) : epochOf(v.tz, join(v.local, getT(toTime(plainTime))), 'compatible'), v.tz, v.cal);
    }
    withTimeZone(timeZone) { var v = this.#v; return new ZonedDateTime(v.ns, toZone(timeZone), v.cal); }
    withCalendar(calendar) { var v = this.#v; return new ZonedDateTime(v.ns, v.tz, toCalendar(calendar)); }
    add(duration, options_ = undefined) { return zonedAddTo(this.#v, toDuration(duration), options_); }
    subtract(duration, options_ = undefined) { return zonedAddTo(this.#v, flipped(toDuration(duration)), options_); }
    until(other, options_ = undefined) { return zonedDiff(false, this.#v, other, options_); }
    since(other, options_ = undefined) { return zonedDiff(true, this.#v, other, options_); }
    round(roundTo) {
      this.#v;
      var v = getZ(this), o = roundOptions(roundTo, 3), ns;
      if (o.unit === 'day') checkInc(o.inc, 1, true); else checkInc(o.inc, maxInc(o.unit), false);
      if (o.unit === 'nanosecond' && o.inc === 1) return new ZonedDateTime(v.ns, v.tz, v.cal);
      if (o.unit === 'day') {
        var start = startOfDay(v.tz, v.local), end = startOfDay(v.tz, addDays(v.local, 1));
        var past = v.ns - start, len = end - start;
        ns = start + round(past < len ? past : len - 1n, len, o.mode);  // the clocks may go back into this day after the next one began
      } else {
        var dt = roundDT(v.local, o.inc, o.unit, o.mode);
        ns = interpret(dt, dt, 'option', offsetAt(v.tz, v.ns), v.tz, 'compatible', 'prefer', false);
      }
      return new ZonedDateTime(ns, v.tz, v.cal);
    }
    equals(other) { var v = this.#v, o = getZ(toZDT(other)); return v.ns === o.ns && sameZone(v.tz, o.tz) && v.cal === o.cal; }
    toString(options_ = undefined) {
      var v = this.#v, o = options(options_), show = option(o, 'calendarName', SHOWCAL, 'auto'), digits = digitsOf(o), offset = option(o, 'offset', ['auto', 'never'], 'auto'), mode = modeOf(o, 'trunc'),
          smallest = unitOf(o, 'smallestUnit'), name = option(o, 'timeZoneName', ['auto', 'never', 'critical'], 'auto'), p = timePrecision({ smallest: smallest, digits: digits });
      return zonedText(v, roundPos(v.ns, LEN[p[1]] * BigInt(p[2]), mode), p[0], show, offset, name);
    }
    toJSON() { var v = this.#v; return zonedText(v, v.ns, 'auto', 'auto', 'auto', 'auto'); }
    toLocaleString(locales = undefined, options_ = undefined) { var v = this.#v; return zonedText(v, v.ns, 'auto', 'auto', 'auto', 'auto'); }
    valueOf() { noValue(); }
    startOfDay() { this.#v; var v = getZ(this); return new ZonedDateTime(startOfDay(v.tz, v.local), v.tz, v.cal); }
    getTimeZoneTransition(directionParam) {
      var v = this.#v, o = unitArg(directionParam, 'direction'), next = option(o, 'direction', ['next', 'previous']) === 'next';
      if (fixed(v.tz) !== undefined) return null;
      var sec = fdiv(v.ns, SEC), at = G.tzTransition(v.tz, Number(next || sec * SEC === v.ns ? sec : sec + 1n), next);
      if (at === undefined || !validNs(at = BigInt(at) * SEC)) return null;
      return new ZonedDateTime(at, v.tz, v.cal);
    }
    toInstant() { return new Instant(this.#v.ns); }
    toPlainDate() { this.#v; var v = getZ(this); return new PlainDate(v.local.y, v.local.m, v.local.d, v.cal); }
    toPlainTime() { this.#v; return makeTime(getZ(this).local); }
    toPlainDateTime() { this.#v; var v = getZ(this); return makeDT(v.local, v.cal); }
  }
  function zonedText(v, ns, precision, show, offset, name) {
    var o = offsetAt(v.tz, ns), dt = fromUtc(ns + o);
    return dateText(dt) + 'T' + timeText(dt, precision) + (offset === 'never' ? '' : offsetMinText(o)) + (name === 'never' ? '' : name === 'critical' ? '[!' + v.tz + ']' : '[' + v.tz + ']') + calText(v.cal, show);
  }
  function zonedAddTo(v, d, opts) { var overflow = overflowOf(options(opts)); return new ZonedDateTime(addZoned(v.ns, v.tz, inner(d), overflow, v.cal), v.tz, v.cal); }
  function zonedDiff(since, v, other, opts) {
    var o = getZ(toZDT(other)), r;
    sameCal(v.cal, o.cal);
    var s = differenceSettings(since, options(opts), 0, 9, [], 'nanosecond', 'hour');
    if (!isDate(s.largest)) {
      r = build(diffInstants(v.ns, o.ns, s), s.largest);
    } else {
      if (!sameZone(v.tz, o.tz)) bad('The time zones differ: only units of time can be counted between them');
      if (v.ns === o.ns) return new Duration();
      r = build(diffZonedRounded(v.ns, o.ns, v.tz, s, v.cal), 'hour');
    }
    return since ? flip(getU(r)) : r;
  }

  // The getters the classes share, each given an object's date and time.
  var fields = {
    __proto__: null,
    calendarId: (v, s) => s.cal, era: () => undefined, eraYear: () => undefined,
    year: (v) => v.y, month: (v) => v.m, monthCode: (v) => monthCodeOf(v.m), day: (v) => v.d,
    hour: (v) => v.h, minute: (v) => v.mi, second: (v) => v.s, millisecond: (v) => v.ms, microsecond: (v) => v.us, nanosecond: (v) => v.ns,
    dayOfWeek: dayOfWeek, dayOfYear: dayOfYear, weekOfYear: (v) => weekOf(v)[0], yearOfWeek: (v) => weekOf(v)[1], daysInWeek: () => 7,
    daysInMonth: (v) => monthDays(v.y, v.m), daysInYear: (v) => leap(v.y) ? 366 : 365, monthsInYear: () => 12, inLeapYear: (v) => leap(v.y)
  };
  // The same in the other calendars, given the calendar and what view gives.
  var calFields = {
    __proto__: null,
    era: (C, c) => C.eras && cals().era(C, c)[0], eraYear: (C, c) => C.eras && cals().era(C, c)[1],
    year: (C, c) => c.y, month: (C, c) => c.m, monthCode: (C, c) => c.code, day: (C, c) => c.d,
    dayOfYear: (C, c) => c.day - cals().starts(C, c.y)[0] + 1, weekOfYear: () => undefined, yearOfWeek: () => undefined,
    daysInMonth: (C, c) => { var s = cals().starts(C, c.y); return s[c.m] - s[c.m - 1]; }, daysInYear: (C, c) => { var s = cals().starts(C, c.y); return s[s.length - 1] - s[0]; },
    monthsInYear: (C, c) => cals().count(C, c.y), inLeapYear: (C, c) => cals().leap(C, c.y)
  };
  function share(C, slots, names) {
    for (var i = 0; i < names.length; i++) (function (k, f, g) {
      var get = gopd({ get [k]() {
        var s = isObj(this) ? slots(this) : undefined;
        if (s === undefined) throw new TypeError('get Temporal.' + C.name + '.prototype.' + k + ' was called on something else');
        var v = s.local || s;
        return g !== undefined && !isISO(v) ? g(calOf(v), view(v)) : f(v, s);
      } }, k).get;
      defp(C.prototype, k, { get: get, enumerable: false, configurable: true });
    })(names[i], fields[names[i]], calFields[names[i]]);
  }
  var gYM = ['calendarId', 'era', 'eraYear', 'year', 'month', 'monthCode', 'daysInMonth', 'daysInYear', 'monthsInYear', 'inLeapYear'], gD = [...gYM, 'day', 'dayOfWeek', 'dayOfYear', 'weekOfYear', 'yearOfWeek', 'daysInWeek'],
      gT = ['hour', 'minute', 'second', 'millisecond', 'microsecond', 'nanosecond'];
  share(PlainDate, getD, gD);
  share(PlainTime, getT, gT);
  share(PlainDateTime, getDT, [...gD, ...gT]);
  share(ZonedDateTime, getZ, [...gD, ...gT]);
  share(PlainYearMonth, getYM, gYM);
  share(PlainMonthDay, getMD, ['calendarId', 'monthCode', 'day']);

  function nowNs() { return BigInt(G.nowUs()) * US; }
  function nowIn(tz) { return localAt(tz === undefined ? G.tzLocal() : toZone(tz), nowNs()); }
  var now = {
    timeZoneId() { return G.tzLocal(); },
    instant() { return new Instant(nowNs()); },
    plainDateTimeISO(temporalTimeZoneLike = undefined) { return makeDT(nowIn(temporalTimeZoneLike), 'iso8601'); },
    zonedDateTimeISO(temporalTimeZoneLike = undefined) { var tz = temporalTimeZoneLike === undefined ? G.tzLocal() : toZone(temporalTimeZoneLike); return new ZonedDateTime(nowNs(), tz, 'iso8601'); },
    plainDateISO(temporalTimeZoneLike = undefined) { var d = nowIn(temporalTimeZoneLike); return new PlainDate(d.y, d.m, d.d, 'iso8601'); },
    plainTimeISO(temporalTimeZoneLike = undefined) { return makeTime(nowIn(temporalTimeZoneLike)); }
  };
  function tag(o, name) { defp(o, Symbol.toStringTag, { value: name, writable: false, enumerable: false, configurable: true }); }
  var T = {}, Now = {}, all = [Duration, Instant, PlainDate, PlainDateTime, PlainMonthDay, PlainTime, PlainYearMonth, ZonedDateTime];
  for (var k in now) def(Now, k, now[k]);
  tag(Now, 'Temporal.Now');
  for (var i = 0; i < all.length; i++) { tag(all[i].prototype, 'Temporal.' + all[i].name); def(T, all[i].name, all[i]); }
  def(T, 'Now', Now);
  tag(T, 'Temporal');
  G.temporalInstant = function (ms) { return new Instant(BigInt(ms) * MS); };
  return T;
}))JS";

void init_lib_temporal(StateImpl& I) {
  struct {
    const char* name;
    NativeFn f;
    int n;
  } const natives[] = {{"tzName", tz_name_fn, 1}, {"tzPrimary", tz_primary_fn, 1}, {"tzLocal", tz_local_fn, 0}, {"tzOffset", tz_offset_fn, 2}, {"tzTransition", tz_transition_fn, 3}, {"nowUs", now_us, 0}};
  for (auto& n : natives) I.set_data(I.generics, n.name, ov(I.new_native(n.name, n.f, n.n)));
}

FN(date_toTemporalInstant) {
  StateImpl& I = *S.I;
  Value get = I.get_data(I.generics, I.intern_ascii("getTime")), t, r;
  if (!I.call(get, a.this_val, nullptr, 0, t)) return NRes::err();
  if (!I.call(I.get_data(I.generics, I.intern_ascii("temporalInstant")), Value(), &t, 1, r)) return NRes::err();
  return NRes::ret(r);
}

void StateImpl::want_temporal(std::string_view src) {
  if (!has_temporal && src.find("Temporal") != std::string_view::npos) make_temporal();
}

void StateImpl::make_temporal() {
  if (has_temporal || compiling_prelude) return;
  has_temporal = true;
  compiling_prelude = true;
  run_depth++;  // nothing holds the parts of it yet: no collection
  next_priv = main_privs;
  FuncProto* p = compile(kTemporal, "<prelude>");
  Value f, args[2] = {get_data(generics, intern_ascii("def")), ov(generics)}, made;
  bool ok = p && call(ov(new_closure(p)), Value(), nullptr, 0, f) && call(f, Value(), args, 2, made);
  run_depth--;
  compiling_prelude = false;
  if (!ok) {
    Result r = error_result();
    fprintf(stderr, "nfcast-js: Temporal failed: %s: %s\n%s\n", r.exc_type.c_str(), r.message.c_str(), r.stack.c_str());
    abort();
  }
  set_data(global, "Temporal", made);
  Object* dates = as_obj(get_data(as_obj(get_data(generics, intern_ascii("DateCtor"))), a_prototype));
  set_data(dates, "toTemporalInstant", ov(new_native("toTemporalInstant", date_toTemporalInstant, 0)));
}

}  // namespace js
}  // namespace nfcast
