# String#ascii_only?: true when every byte is below 128 (empty, ASCII, and ASCII in a binary-tagged copy), false with any
# UTF-8 character or high byte.
["", "abc", "a b\t~\x7f", "é", "abc日本", "\xff".b, "plain".b].map { |s| s.ascii_only? }
