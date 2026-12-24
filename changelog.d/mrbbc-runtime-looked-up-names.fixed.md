- mrbbc: a program's method that the runtime looks up by name (`to_ary`, `coerce`, an override of a builtin) was missed
  under `--no-sym-names` unless it was the last method of its class; its name now keeps its string, and so does a private method's,
  which its NoMethodError showed as `<sym>`.
