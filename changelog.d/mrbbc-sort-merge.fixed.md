- mrbbc: `Array#sort` compares Integers exactly (those past 2^53 could come out in the wrong order), and is a merge sort: 1.2 ms rather
  than 273 ms for 15,000 Integers. A Symbol block of a core method (`rows.map(&:first)`) keeps the method it found: `sort_by(&:first)` of as
  many rows takes 1.2 ms rather than 18 ms.
