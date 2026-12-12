- The mrbbc Cortex-M4F leg of the lowering suite (`MRBBC_TARGET=cortex-m4`) links each program with the runtime trimmed to
  it (`-DMRBBC_NO_REGEXP=1` and the builtin codes it reaches, from `scripts/mrbbc-used-builtins.rb`), as the Wio firmware
  does, instead of the whole runtime with Onigmo. The whole runtime no longer fits the 512 KiB flash of the leg's
  `ary_fill`, `hash_subclass`, `ary_zip_enum` and `ary_arg_recv`; the largest trimmed program is about 313 KB. A program
  that makes a Regexp keeps the whole runtime: `NAME.regexp` marks it (`ary_at_slice`, `hash_default_match_offsets`,
  `str_affix_splat`, `str_regex_aref`).
