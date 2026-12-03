# pack/unpack directives: C, U, E, e, f
bytes = [0, 0, 0, 0, 0, 0, 0xf8, 0x7f].pack('C*')
nan = bytes.unpack('E')[0]
r = []
r << nan.nan?
r << [1.5].pack('E').unpack('C*')
r << [1.5].pack('e').unpack1('e')
r << [0.25].pack('E').unpack1('E')
r << [-2.0].pack('E').unpack('E')
r << [65, 66, 255].pack('C*').unpack('C*')
r << [0x3042, 0x41].pack('U*').unpack('U*')
r << "あA".unpack('U*')
r << "xyz".unpack1('C')
r << "".unpack1('C').nil?
r << "ab".unpack('E')
r << [0x7f].pack('C').unpack1('U')
r << [0x41].pack('U').bytesize
r
