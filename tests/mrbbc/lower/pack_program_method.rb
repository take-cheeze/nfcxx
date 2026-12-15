# a program method named pack or unpack1 leaves Array#pack and String#unpack1 to the receivers it is not defined for
class Archive
  def self.pack(files, key: 0)
    files.size + key
  end

  def unpack1(fmt)
    fmt * 2
  end
end
r = []
r << [0x44, 0x58].pack('C*')
r << Archive.pack([1, 2], key: 3)
r << "AB".unpack1('C')
r << Archive.new.unpack1('x')
r
