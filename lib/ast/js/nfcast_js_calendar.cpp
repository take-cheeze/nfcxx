// nfcast-js: the calendars of Temporal other than iso8601 (docs/notes/nfcast-js.md), compiled when a program first names one.
//
// The month lengths of islamic-umalqura are ICU's table for 1300 to 1600; those of chinese and dangi were computed from the new
// moons and solar terms in local time (UTC+8, UTC+9 and what was used there before).
//
// A calendar's year is where its months start, in days since the epoch: the arithmetic below needs nothing else of it.
#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

static const char kCalendars[] = R"JS((function (epochDays, fromDays, isLeap) {
  'use strict';
  var RangeError = globalThis.RangeError, Math = globalThis.Math, parseInt = globalThis.parseInt, floor = Math.floor, ceil = Math.ceil;
  function mod(a, b) { return a - b * floor(a / b); }
  function pad(n) { return n < 10 ? '0' + n : '' + n; }
  function cmp(a, b) { return a < b ? -1 : a > b ? 1 : 0; }
  // The starts of the months that have these LENGTHS, from the day S on, and of the month after them.
  function months(s, lengths) { var r = [s]; for (var i = 0; i < lengths.length; i++) r[i + 1] = r[i] + lengths[i]; return r; }

  // Each calendar: year(y): the starts; guess(day): about which year a day is in; month codes up to MAX; LUNI: years of 12 or
  // 13 months, leapAt(y): where the leap month is (from 0; -1: nowhere); YEAR: the days of a leap year; eras: [name, year 1 of
  // it, first day (undefined: from year 1 on), direction].
  function gregorian(off, eras) {
    return { max: 12, days: 366, eras: eras, guess: function (n) { return fromDays(n).y + off; },
      year: function (y) { var r = []; y -= off; for (var m = 1; m < 13; m++) r[m - 1] = epochDays(y, m, 1); r[12] = epochDays(y + 1, 1, 1); return r; } };
  }
  function coptic(off, eras) {
    return { max: 13, days: 366, eras: eras, guess: function (n) { return floor((4 * (n + 615558) + 1463) / 1461) + off; },
      year: function (y) { y -= off; var s = -615558 + 365 * (y - 1) + floor(y / 4), r = []; for (var m = 0; m < 13; m++) r[m] = s + 30 * m; r[13] = r[12] + (mod(y, 4) === 3 ? 6 : 5); return r; } };
  }
  function islamic(epoch, table) {
    var starts = [], first = 1300;
    if (table) { starts[0] = tabular(first)[0]; for (var i = 0; i < 301; i++) starts[i + 1] = lunar(starts[i], table, 3, i, 12)[12]; }
    function tabular(y) { var s = epoch + 354 * (y - 1) + floor((3 + 11 * y) / 30), r = []; for (var m = 0; m < 12; m++) r[m] = s + 29 * m + ceil(m / 2); r[12] = s + 354 + (mod(14 + 11 * y, 30) < 11 ? 1 : 0); return r; }
    return { max: 12, days: 355, eras: [['ah', 1], ['bh', 0, undefined, -1]], guess: function (n) { return floor((30 * (n - epoch) + 10646) / 10631); },
      year: function (y) { return table && y >= first && y <= 1600 ? lunar(starts[y - first], table, 3, y - first, 12) : tabular(y); } };
  }
  // The I-th year of TABLE, W hexadecimal digits each: a bit for each month, set if it has 30 days and not 29.
  function bits(table, w, i) { var s = '0x'; for (var k = 0; k < w; k++) s += table[i * w + k]; return +s; }
  function lunar(s, table, w, i, n) { var v = bits(table, w, i), r = [s]; for (var m = 0; m < n; m++) r[m + 1] = r[m] + 29 + (v >> m & 1); return r; }

  function hebrewElapsed(y) {
    var m = floor((235 * y - 234) / 19), p = 12084 + 13753 * m, d = 29 * m + floor(p / 25920);
    return mod(3 * (d + 1), 7) < 3 ? d + 1 : d;
  }
  function hebrewStart(y) {
    var a = hebrewElapsed(y - 1), b = hebrewElapsed(y), c = hebrewElapsed(y + 1);
    return -2092590 + b + (c - b === 356 ? 2 : b - a === 382 ? 1 : 0);
  }
  function hebrewLeap(y) { return mod(7 * y + 1, 19) < 7; }
  var hebrew = { max: 12, luni: true, eras: [['am']], syn: 765433 / 25920, instead: function (n) { return n + 1; }, hasLeap: function (n) { return n === 5; },
    guess: function (n) { return floor((n + 2092590) / 365.2468) + 1; }, leapAt: function (y) { return hebrewLeap(y) ? 5 : -1; },
    year: function (y) {
      var s = hebrewStart(y), n = mod(hebrewStart(y + 1) - s, 10), a = [30, n === 5 ? 30 : 29, n === 3 ? 29 : 30, 29, 30], b = [29, 30, 29, 30, 29, 30, 29];
      return months(s, hebrewLeap(y) ? [...a, 30, ...b] : [...a, ...b]);
    } };

  // Chinese and Korean years: 1900 on from TABLE (5 digits a year: the months, and from bit 13 on where the leap month is).
  // Outside it from the mean new moons and solar terms, which is only near what was, or will be, in use.
  function chinese(table) {
    var SYN = 29.530588861, MOON = 10963.093, TERM = 365.242189 / 12, SOLSTICE = 10947.656, count = table.length / 5, starts = [-25537];
    for (var i = 0; i < count; i++) { var v = bits(table, 5, i); starts[i + 1] = lunar(starts[i], table, 5, i, v >> 13 ? 13 : 12)[v >> 13 ? 13 : 12]; }
    function known(y) { return y >= 1900 && y < 1900 + count; }
    function moon(k) { return floor(MOON + k * SYN); }
    function firstMoon(y) { var d = floor(SOLSTICE + (2 + 12 * (y - 2000)) * TERM); return ceil((d + 1 - MOON) / SYN) - 1; }  // of the month with the second term after the solstice
    function term(s) { return ceil((s - SOLSTICE) / TERM); }
    return { max: 12, luni: true, syn: SYN, instead: function (n) { return n; }, hasLeap: function () { return true; }, guess: function (n) { return fromDays(n).y; },
      year: function (y) {
        if (known(y)) return lunar(starts[y - 1900], table, 5, y - 1900, bits(table, 5, y - 1900) >> 13 ? 13 : 12);
        var r = [], k = firstMoon(y), end = firstMoon(y + 1);
        for (var i = k; i < end; i++) r[i - k] = moon(i);
        if (y === 1900 + count) r[0] = starts[count];
        r[end - k] = y === 1899 ? starts[0] : moon(end);
        return r;
      },
      leapAt: function (y) {
        if (known(y)) { var l = bits(table, 5, y - 1900) >> 13; return l ? l : -1; }
        var k = firstMoon(y), end = firstMoon(y + 1);
        if (end - k === 13) for (var i = k; i < end; i++) if (term(moon(i)) === term(moon(i + 1))) return i - k;
        return -1;
      } };
  }
  var persianLate = [1503, 1602, 1635, 1668, 1701, 1734, 1767, 1800, 1833, 1866, 1899, 1932, 1965, 1998, 2031, 2060, 2064, 2097, 2130, 2159, 2163, 2192, 2196, 2225, 2229, 2258,
    2262, 2291, 2295, 2324, 2328, 2357, 2361, 2390, 2394, 2423, 2427, 2456, 2460, 2489, 2493, 2522, 2526, 2555, 2559, 2588, 2592, 2621, 2625, 2654, 2658, 2687,
    2691, 2720, 2724, 2749, 2753, 2757, 2782, 2786, 2790, 2819, 2823, 2848, 2852, 2856, 2881, 2885, 2889, 2914, 2918, 2922, 2947, 2951, 2955, 2980, 2984, 2988];  // years that start a day before the 33-year rule says
  function persianStart(y) { return -492268 + 365 * (y - 1) + floor((8 * y + 21) / 33) - (persianLate.indexOf(y) >= 0 ? 1 : 0); }
  var CE = [['ce', 1], ['bce', 0, undefined, -1]], AH = '5552ab9372b657636cb55aaa95649e95d2ba5b53aab4ba9652e2ad56db5a752f25e8ad16a56ab56b4da9b92b2564ba9b35a6d95d4da5d4aa955369752f46e96d46a953525d4bd9ba3b4b69' +
      'b2aa554ada5d2da6d9eaae94d2ac564aea6d56ad55d4aa9352ba5b53a6b5ea9d52d29a554ad56daea6e4ed1da2aaa95a2da5b9bb27646c95552ab4dbaba5b4da9d52aa592d26d8ed2daad5' +
      'aa5a4b4979372b6975d69d52c9592b25b4db9d55d2da5d4aa9554daad3aabd2bc4b89a9552d5adb6a6d4dc9d92aa69562ae56d36ab55aaa94d49d95d2ba5b55aad55a9a92e26e55dada6d4' +
      '6a5b27a4d4ad56db5a754f49e92d26a563566b5baab92b2568ba9b55aada5b4da9b52a9a536276575af26d46a95552ad4bd9ba574b69b52a9552da5d4daad96b2e95e2ac9692eaad56ad65' +
      'd4ad1562bc5b53a6b5db2d64d29a554ad96daea6e8ed1da4d4aa6a2da5b9b72b686d16554ab95b2ba5b5da9d52ca694e46e95d4daad5aaaa4d49b9374b6975d6ad52aa594b2ab55bad95d2' +
      'dc5d92b25555ab55b4ba97a2745593aab4d69d65d2ba5b4aa954ad15d2dd9da5b45a952d25b8b717656db6aacaa9652b15b2bb5b6daab94d46a8d52da9d55a755749f13e4aa965566b5baa' +
      'b94';
  var of = {
    __proto__: null,
    buddhist: gregorian(543, [['be']]),
    chinese: chinese('116d20075200ea50b64a0064b00a9b0955a0056a00b5905752007520db2500b2500a4b0b4ab002ad0056b04b6900da90fd9200e9200d250da4d00a56002b6095b5006d400ea905e9200e92' +
      '0cd260052b00a570b2b600b5a006d406ec9007490f69300a930052b0ca5b00aad0056a09b5500ba400b4905a9300a950f52d0053600aad0b5aa005b200da507d4a00d4a10a9500a9700556' +
      '0cab500ad5006d208ea500ea50064a06c9700a9b0f55a0056a00b690b75200b5200b250964b00a4b114ab002ad0056d0cb6900da900d9209d2500d2515a4d00a56002b60c5b5006d500ea9' +
      '0be9200e9200d2606a5600a57114d60035a006d50b6c900749006930952b0052b00a5b0555a0056a0fb5500ba400b490ba9300a950052d08aad00ab5135aa005d200da50dd4a00d4a00c95' +
      '0952e0055600ab5055b2006d20cea5007250064b0ac9700cab0055a06ad600b691775200b5200b250da4b00a4b004ab0a55b005ad00b6a05b5200d920fd2500d2500a550b4ad004b6005b5' +
      '06daa00ec911e9200e9200d260ca5600a5700556086d5007550074906e93006930f52b0052b00a5b0b55a0056a00b650974a00b4a11a9500a950052d0caad00ab5005aa08ba500da500d4a' +
      '07c9500c960f94e0055600ab50b5b2006d200ea508e4a0068b10c97004ab0055b0cad600b6a007520972500b4500a8b0549b004ab'),
    coptic: coptic(0, [['am']]),
    dangi: chinese('116d20075200ea50ae4a0054b00a97095560056a00b5505752007520d72500b2500a4b0b29b00aad0056a04b6900ba90fb5200d9200d250ba4d00956002b5095ad006d400da905d9200e92' +
      '0cd260052700a570b2b600ada006d406ea9007490f69300a930052b0ca5b0096d00b6a09b5400ba400b4905a9300a950f52b0052d00aad0b56a00db200da407d4900d4a11a9500a9600556' +
      '0cab500ad5006d208ea500ea500e4a06c9600a9b0f5560056a00b590b75200752007250964b00a4b112ab002ad0056b0cb6900da900d9209b2500d2515a4d00a56002b60d5ad006d400da9' +
      '0bd9200e9200d2606a5600a57112b600b5a006d40aec90074900693095270052b00a5b0555a0036a0fb5500ba400b490ba9300a950052d06a5d00aad135aa005d200da50bd4a00d4a00a95' +
      '0952d0055600ab5055aa006d20cea500ea500e4a0ac9600c9b0055a06ad500b69177520075200b250d64b00a4b004ab0a55b0056d00b6905b5200d920fd2500d2500a4d0b4ad002b6005b5' +
      '06da9'),
    ethioaa: coptic(5776, [['aa']]),
    ethiopic: coptic(276, [['am', 1], ['aa', -5499]]),
    gregory: gregorian(0, CE),
    hebrew: hebrew,
    indian: { max: 12, days: 366, eras: [['shaka']], guess: function (n) { return fromDays(n).y - 78; },
      year: function (y) { var l = isLeap(y + 78); return months(epochDays(y + 78, 3, l ? 21 : 22), [l ? 31 : 30, 31, 31, 31, 31, 31, 30, 30, 30, 30, 30, 30]); } },
    'islamic-civil': islamic(-492148),
    'islamic-tbla': islamic(-492149),
    'islamic-umalqura': islamic(-492148, AH),
    japanese: gregorian(0, [['reiwa', 2019, epochDays(2019, 5, 1)], ['heisei', 1989, epochDays(1989, 1, 8)], ['showa', 1926, epochDays(1926, 12, 25)], ['taisho', 1912, epochDays(1912, 7, 30)], ['meiji', 1868, epochDays(1873, 1, 1)], ...CE]),
    persian: { max: 12, days: 366, eras: [['ap']], guess: function (n) { return fromDays(n).y - 621; },
      year: function (y) { var r = months(persianStart(y), [31, 31, 31, 31, 31, 31, 30, 30, 30, 30, 30]); r[12] = persianStart(y + 1); return r; } },
    roc: gregorian(-1911, [['roc', 1], ['broc', 0, undefined, -1]])
  };
  for (var id in of) { of[id].id = id; of[id].kept = -Infinity; }
  var ALIAS = { __proto__: null, islamicc: 'islamic-civil', 'ethiopic-amete-alem': 'ethioaa' };

  function starts(C, y) {  // the last year asked for is asked for again and again
    if (C.kept !== y) {
      if (!(y >= -300000 && y <= 300000)) throw new RangeError('The year is out of range');
      C.s = C.year(y), C.leap = C.luni ? C.leapAt(y) : -1, C.kept = y;
    }
    return C.s;
  }
  function count(C, y) { return starts(C, y).length - 1; }
  function codeOf(C, y, m) {
    starts(C, y);
    var l = C.leap;
    return l < 0 || m <= l ? 'M' + pad(m) : 'M' + pad(m - 1) + (m === l + 1 ? 'L' : '');
  }
  function numberOf(code) { return +(code[1] + code[2]); }
  // The month CODE in the year Y; 0: it has none.
  function monthOf(C, y, code) {
    starts(C, y);
    var n = numberOf(code), l = C.leap;
    if (code.length > 3) return l === n ? n + 1 : 0;
    return l >= 0 && n > l ? n + 1 : n;
  }
  function checkCode(C, code) {
    var n = numberOf(code);
    if (n < 1 || n > C.max || (code.length > 3 && !(C.luni && C.hasLeap(n)))) throw new RangeError('There is no month ' + code + ' in the calendar ' + C.id);
  }
  function monthNear(C, y, code, overflow) {
    var m = monthOf(C, y, code);
    if (m) return m;
    if (overflow === 'reject') throw new RangeError('There is no month ' + code + ' in the year ' + y);
    return monthOf(C, y, 'M' + pad(C.instead(numberOf(code))));
  }
  function dayIn(C, y, m, d, overflow) {
    var s = starts(C, y), n = s[m] - s[m - 1];
    if (d > n) { if (overflow === 'reject') throw new RangeError('Invalid date'); d = n; }
    return s[m - 1] + d - 1;
  }
  function view(C, day) {
    var y = C.guess(day), m = 1;
    while (starts(C, y)[0] > day) y--;
    while (starts(C, y + 1)[0] <= day) y++;
    var s = starts(C, y);
    while (s[m] <= day) m++;
    return { y: y, m: m, d: day - s[m - 1] + 1, code: codeOf(C, y, m), day: day };
  }
  // A count of the months since some month: the new moon nearest to a start tells.
  function indexOf(C, y, m) { return C.luni ? Math.round((starts(C, y)[m - 1] - 10963) / C.syn) : y * C.max + m - 1; }
  function atIndex(C, i) {
    if (!C.luni) { var y = floor(i / C.max); return { y: y, m: i - y * C.max + 1 }; }
    if (!(i > -4e6 && i < 4e6)) throw new RangeError('The month is out of range');
    return view(C, floor(10963 + i * C.syn) + 14);
  }
  return {
    of: of,
    id: function (s) { return ALIAS[s] || (of[s] ? s : undefined); },
    view: view,
    // The day of { year, month and/or monthCode, day }.
    day: function (C, y, m, code, d, overflow) {
      if (code !== undefined) checkCode(C, code);
      var n = count(C, y);
      if (code !== undefined) {
        var at = monthNear(C, y, code, overflow);
        if (m !== undefined && m !== at) throw new RangeError('month and monthCode disagree');
        m = at;
      } else if (m > n) {
        if (overflow === 'reject') throw new RangeError('Invalid month');
        m = n;
      }
      return dayIn(C, y, m, d, overflow);
    },
    add: function (C, c, years, months, overflow) {
      var y = c.y + years, m = monthNear(C, y, c.code, overflow);
      if (months) { var to = atIndex(C, indexOf(C, y, m) + months); y = to.y, m = to.m; }
      return dayIn(C, y, m, c.d, overflow);
    },
    until: function (C, a, b, largest) {  // [years, months, days]; a is not b
      var sign = a.day < b.day ? 1 : -1, years = 0, y = a.y, m = a.m, n;
      if (largest === 'year') {
        years = b.y - a.y;
        // too many if the month is past the last one: as it is, or as what the last year has instead of it
        if (years && (sign * (cmp(a.code, b.code) || a.d - b.d) > 0 || sign * (monthNear(C, b.y, a.code, 'constrain') - b.m || a.d - b.d) > 0)) years -= sign;
        y += years;
        m = monthNear(C, y, a.code, 'constrain');
      }
      n = indexOf(C, b.y, b.m) - indexOf(C, y, m);
      if (n && sign * (a.d - b.d) > 0) n -= sign;
      if (n) { var to = atIndex(C, indexOf(C, y, m) + n); y = to.y, m = to.m; }
      return [years, n, b.day - dayIn(C, y, m, a.d, 'constrain')];
    },
    // The last day up to the end of 1972 that is the day D of the month CODE; for leap months that were too rare the first one after that.
    reference: function (C, code, d, overflow) {
      checkCode(C, code);
      var END = 1095, top = view(C, END).y, most = 0, y, m, s, rare = C.luni && C !== hebrew && code.length > 3;
      for (y = top; y >= top - 72; y--) if ((m = monthOf(C, y, code))) { s = starts(C, y); most = Math.max(most, s[m] - s[m - 1]); }
      if (rare) most = 30;  // such a month of 30 days may be too long ago
      if (d > most) { if (overflow === 'reject') throw new RangeError('Invalid day'); d = most; }
      for (;;) {
        for (y = top; y >= top - 72; y--) if ((m = monthOf(C, y, code))) { s = starts(C, y); if (s[m] - s[m - 1] >= d && s[m - 1] + d - 1 <= END) return s[m - 1] + d - 1; }
        for (y = top + 1; rare && y <= 2035; y++) if ((m = monthOf(C, y, code))) { s = starts(C, y); if (s[m] - s[m - 1] >= d) return s[m - 1] + d - 1; }
        if (!rare || overflow === 'reject') throw new RangeError('There is no such month and day');
        code = 'M' + code[1] + code[2], rare = false;
      }
    },
    era: function (C, c) {  // [era, year of it]
      for (var i = 0; i < C.eras.length; i++) {
        var e = C.eras[i];
        if (i === C.eras.length - 1 || (e[2] === undefined ? c.y >= e[1] : c.day >= e[2])) return [e[0], e[1] === undefined ? c.y : e[3] ? 1 - c.y : c.y - e[1] + 1];
      }
      return [undefined, undefined];
    },
    yearOf: function (C, era, n) {
      if (era === 'ad') era = 'ce'; else if (era === 'bc') era = 'bce';
      for (var i = 0; i < C.eras.length; i++) { var e = C.eras[i]; if (e[0] === era) return e[1] === undefined ? n : e[3] ? 1 - n : n + e[1] - 1; }
      throw new RangeError('There is no era ' + era + ' in the calendar ' + C.id);
    },
    leap: function (C, y) { var s = starts(C, y); return C.luni ? s.length === 14 : s[s.length - 1] - s[0] === C.days; },
    starts: starts, count: count
  };
}))JS";

static NRes load_calendars(State& S, const CallArgs&, void*) {
  StateImpl& I = *S.I;
  I.compiling_prelude = true;
  FuncProto* p = I.compile(kCalendars, "<prelude>");
  I.compiling_prelude = false;
  Value f;
  if (!p || !I.call(ov(I.new_closure(p)), Value(), nullptr, 0, f)) return NRes::err();
  return NRes::ret(f);
}

void init_lib_calendar(StateImpl& I) { I.set_data(I.generics, "loadCalendars", ov(I.new_native("loadCalendars", load_calendars, 0))); }

}  // namespace js
}  // namespace nfcast
