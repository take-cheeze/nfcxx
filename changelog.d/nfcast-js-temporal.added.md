- nfcast-js: `Temporal`, with the ISO 8601 calendar and the system's time zones; it takes no time or memory until a program
  mentions it. `Date` uses the local time zone instead of UTC, parses the date strings browsers accept (`12/24/2026`,
  `Dec 24, 2026 10:00 PM`), and `toLocaleString` writes the `en-US` form.
