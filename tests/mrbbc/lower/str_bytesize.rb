class ByteSizeOverride
  def bytesize
    42
  end
end
s = "日本語"
["".bytesize, "abc".bytesize, s.bytesize, s.__send__(:bytesize), ["", "x", "日本語"].map(&:bytesize), ByteSizeOverride.new.bytesize]
