// Temporal's calendars. The dates agree with ICU's, except where its Chinese and Korean years are off (see the notes).
const log = (...a) => console.log(a.map(String).join(' | '));
const err = (f) => { try { return String(f()); } catch (e) { return e.name; } };
const { PlainDate, PlainYearMonth, PlainMonthDay, ZonedDateTime } = Temporal;
const show = (d) => [d.era ?? '-', d.eraYear ?? '-', d.year, d.month, d.monthCode, d.day, d.dayOfYear, d.daysInMonth, d.daysInYear, d.monthsInYear, d.inLeapYear].join(' ');
for (const c of ['buddhist', 'chinese', 'coptic', 'dangi', 'ethioaa', 'ethiopic', 'gregory', 'hebrew', 'indian', 'islamic-civil', 'islamic-tbla', 'islamic-umalqura', 'japanese', 'persian', 'roc']) {
  const a = new PlainDate(2024, 2, 29, c), b = new PlainDate(-1000, 7, 15, c);
  log(c, show(a), show(b), a.add({ years: 3, months: 7, days: 5 }), b.until(a, { largestUnit: 'year' }), a.toPlainYearMonth(), a.toPlainMonthDay(), PlainDate.from({ calendar: c, year: b.year, monthCode: b.monthCode, day: b.day }).equals(b));
}
const h = PlainDate.from({ calendar: 'hebrew', year: 5784, monthCode: 'M05L', day: 30 });
log(h, h.add({ years: 1 }), err(() => h.add({ years: 1 }, { overflow: 'reject' })), h.until(PlainDate.from({ calendar: 'hebrew', year: 5785, monthCode: 'M06', day: 29 }), { largestUnit: 'year' }), h.with({ monthCode: 'M07' }).monthCode);
const zh = (year, monthCode, day) => PlainDate.from({ calendar: 'chinese', year, monthCode, day });
log(zh(1987, 'M06L', 1), zh(2025, 'M01', 1), zh(2025, 'M06L', 1), zh(2033, 'M11L', 1), err(() => PlainDate.from({ calendar: 'chinese', year: 2024, monthCode: 'M06L', day: 1 }, { overflow: 'reject' })), zh(-5000, 'M01', 1).year, PlainDate.from({ calendar: 'dangi', year: 2017, monthCode: 'M05L', day: 1 }));
const showa = new PlainDate(1989, 1, 7, 'japanese');
log(show(showa), show(showa.add({ days: 1 })), PlainDate.from({ calendar: 'japanese', era: 'reiwa', eraYear: 1, month: 4, day: 30 }).era, err(() => PlainDate.from({ calendar: 'japanese', era: 'edo', eraYear: 1, month: 1, day: 1 })), err(() => showa.with({ eraYear: 3 })));
log(PlainMonthDay.from({ calendar: 'chinese', monthCode: 'M09L', day: 1 }), PlainMonthDay.from({ calendar: 'chinese', monthCode: 'M01L', day: 5 }).monthCode, PlainYearMonth.from({ calendar: 'hebrew', year: 5784, month: 6 }), PlainYearMonth.from({ calendar: 'hebrew', year: 5784, month: 6 }).add({ months: 13 }).monthCode, PlainDate.from('2024-01-01[u-ca=islamicc]').calendarId);
log(ZonedDateTime.from('2024-02-10T00:00+08:00[+08:00][u-ca=chinese]').add({ months: 1 }), err(() => PlainDate.from('2024-01-01[u-ca=islamic]')), err(() => PlainYearMonth.from('2024-01[u-ca=hebrew]')), err(() => new PlainDate(2024, 1, 1, 'hebrew').until('2024-02-01')));
