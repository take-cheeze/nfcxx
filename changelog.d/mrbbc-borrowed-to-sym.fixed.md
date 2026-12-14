- mrbbc runtime: `String#to_sym` of a borrowed String (`mrbbc_str_new_static`) names its own bytes; it read past them,
  as a borrowed String has no NUL after its bytes.
