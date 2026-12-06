- mrbbc lowers more of the mruby core methods the Discourse census refused (`mrbbc_core_more`): `Exception#backtrace` (an
  Array of one String, the program's name: the runtime keeps no locations) and `Exception#exception` (itself, or a clone
  with a String message), `reverse_each` without a block (an Array of the elements from the last), `Comparable#clamp`
  (two bounds or a Range) of an Integer, a Float or a String, `Integer#truncate` and `Float#truncate` with digits (CRuby's
  corrected floor and ceil), and `select!`, `keep_if` and `filter!` of an Array or a Hash with a block; `Hash#merge!` with
  keyword pairs; `IO#close`, `closed?` and `rewind` of a File.open's IO (and `closed?` of a standard stream) under the
  libuv runtime; and the ArgumentError of `Hash#key` without its argument, `Module#ancestors` with one and `truncate` with
  two. The census goes from 15291 refusals (mrbbc's own 1146, mruby core 1126) to 15099 (955, 935).
