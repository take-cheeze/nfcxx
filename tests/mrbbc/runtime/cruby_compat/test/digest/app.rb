# digest's C extension (digest 3.2.1, unmodified: digest.c and the MD5, SHA1, SHA2 and RMD160 implementations) lowered, against
# CRuby's own digest. What ActiveSupport::Digest, Digest::UUID and the cache keys use: hexdigest, base64digest, digest, the
# incremental update, and the Digest::Instance methods. `require 'digest'` runs the gem's Ruby part (inline) whose
# `require 'digest.so'` loads Init_digest, and Digest::MD5 and the others load by const_missing (require 'digest/md5').
require 'digest'

def show(label)
  value = yield
  puts "#{label}: #{value.is_a?(String) ? value.b.inspect : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

show('MD5 hexdigest') { Digest::MD5.hexdigest('abc') }
show('SHA1 hexdigest') { Digest::SHA1.hexdigest('abc') }
show('SHA256 hexdigest') { Digest::SHA256.hexdigest('abc') }
show('SHA384 hexdigest') { Digest::SHA384.hexdigest('abc') }
show('SHA512 hexdigest') { Digest::SHA512.hexdigest('abc') }
show('RMD160 hexdigest') { Digest::RMD160.hexdigest('abc') }
show('empty') { [Digest::MD5.hexdigest(''), Digest::SHA256.hexdigest('')] }
show('digest bytes') { Digest::MD5.digest('abc').bytes.first(4) }
show('base64digest') { [Digest::MD5.base64digest('abc'), Digest::SHA256.base64digest('abc')] }
show('incremental') { d = Digest::SHA256.new; d << 'a'; d.update('bc'); [d.hexdigest, d.to_s == d.hexdigest, d.digest_length, d.block_length] }
show('reset') { d = Digest::MD5.new; d << 'zzz'; d.reset; d << 'abc'; d.hexdigest }
show('hexdigest!') { d = Digest::SHA1.new; d << 'abc'; [d.hexdigest!, d.hexdigest] }
show('long input') { Digest::SHA256.hexdigest('x' * 100_000) }
show('binary input') { Digest::MD5.hexdigest("\x00\xff\x10".b) }
show('SHA2 class') { [Digest::SHA2.new(256).update('abc').hexdigest, Digest::SHA2.new(512).hexdigest('abc')[0, 16]] }
show('equality') { [Digest::MD5.new.update('a') == Digest::MD5.new.update('a'), Digest::MD5.new.update('a') == Digest::MD5.hexdigest('a')] }
show('dup') { d = Digest::SHA1.new; d << 'ab'; e = d.dup; e << 'c'; [d.hexdigest, e.hexdigest] }
show('inspect') { Digest::MD5.new.update('abc').inspect }
show('bubblebabble-free class') { [Digest::MD5.ancestors.include?(Digest::Base), Digest::MD5.superclass] }
show('Digest::UUID like') { [Digest::SHA1.digest('x')[0, 2].unpack1('H*'), Digest::MD5.digest('x').unpack('N4').size] }
