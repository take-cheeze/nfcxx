- mrbbc: a large (`--compact`) program is smaller: a Symbol literal is one load, a frozen String literal one call, `raise` with a `raise` of the
  program's goes through the send cache, and Array stores are not inlined. The code of a 700-file sample shrank by 16 %.
