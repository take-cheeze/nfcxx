# openssl's C extension (unmodified; not its Ruby part), under CRuby and lowered: digests, HMAC, PBKDF2, an AES-GCM round
# openssl's Init requires digest and subclasses Digest::Class, which is another extension's: a stand-in
module Digest
  class Class
    def hexdigest
      finish.unpack1('H*')
    end
  end
end
require 'openssl'

def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}"
end

show('sha256') { OpenSSL::Digest.new('SHA256').update('abc').hexdigest }
show('sha1') { OpenSSL::Digest.new('SHA1', 'abc').hexdigest }
show('hmac') do
  h = OpenSSL::HMAC.new('key', 'SHA256')
  h.update('The quick brown fox')
  h.hexdigest
end
show('pbkdf2') { OpenSSL::KDF.pbkdf2_hmac('password', salt: 'salt', iterations: 100, length: 16, hash: 'SHA256').bytes }
key = '0123456789abcdef0123456789abcdef'
iv = 'abcdefghijkl'
sealed = nil
show('gcm seal') do
  c = OpenSSL::Cipher.new('aes-256-gcm')
  c.encrypt
  c.key = key
  c.iv = iv
  c.auth_data = ''
  data = c.update('hello, world') + c.final
  sealed = [data, c.auth_tag]
  [data.bytes, sealed[1].bytesize]
end
show('gcm open') do
  c = OpenSSL::Cipher.new('aes-256-gcm')
  c.decrypt
  c.key = key
  c.iv = iv
  c.auth_tag = sealed[1]
  c.auth_data = ''
  c.update(sealed[0]) + c.final
end
show('random') { OpenSSL::Random.random_bytes(16).bytesize }
show('bad digest') { OpenSSL::Digest.new('NOPE') }
# (a new String of an extension is ASCII-8BIT; only UTF-8 or binary text of the other encoding would show it)
show('encodings') { [OpenSSL::HMAC.new('key', 'SHA256').update('a').digest, OpenSSL::Random.random_bytes(4)].map { |s| [s.encoding, (s + "\xff".b).bytesize] }.inspect }
