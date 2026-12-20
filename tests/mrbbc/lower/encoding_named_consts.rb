list = [Encoding::UTF_8, Encoding::US_ASCII, Encoding::GB18030].freeze
[list.map(&:to_s), Encoding::ASCII.to_s, Encoding::ISO_8859_1.name, Encoding::Windows_31J.equal?(Encoding::SJIS),
 Encoding::Windows_1252.to_s, Encoding::EUC_JP.name, "abc".encoding == Encoding::UTF_8, Encoding::UTF_16.equal?(Encoding::UTF_16LE)]
