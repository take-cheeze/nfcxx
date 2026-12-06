- mrbbc lowers Ruby's `Time` as CRuby 4.0 has it: `Time.now`, `Time.at` (subsecond units, `in:`), `Time.utc`/`gm`,
  `Time.local`/`mktime` and `Time.new` with zones, the calendar accessors, `utc`/`localtime`/`getlocal`, `iso8601`/
  `xmlschema`, `strftime` with CRuby's directives, flags and widths, `to_s` and `inspect` with subseconds, `+`/`-`,
  `Time - Time`, comparisons, `eql?`/`hash` keys, `round`/`floor`/`ceil` of digits, and `Process.clock_gettime(id, unit)`.
  Local time uses the C library in the process's TZ. The Discourse census drops from 14739 to 14632 refusals.
