# bcrypt's C extension (bcrypt_ext.c with its bundled crypt_blowfish, crypt_gensalt and ow-crypt wrapper, unmodified; not
# its Ruby part), under CRuby and lowered: the salt and the hash of BCrypt::Engine's two native methods
def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

engine = BCrypt::Engine
salt_input = "0123456789abcdef"

show('salt 2a cost 4') { engine.__bc_salt('$2a$', 4, salt_input) }
show('salt 2b cost 5') { engine.__bc_salt('$2b$', 5, salt_input) }
show('salt 2y cost 6') { engine.__bc_salt('$2y$', 6, salt_input) }
show('salt 2a cost 12') { engine.__bc_salt('$2a$', 12, salt_input.b) }
show('salt bad prefix') { engine.__bc_salt('$2z$', 4, salt_input) }

salt = engine.__bc_salt('$2a$', 4, salt_input)
show('hash password') { engine.__bc_crypt('password', salt) }
show('hash empty') { engine.__bc_crypt('', salt) }
show('hash unicode') { engine.__bc_crypt("pässwörd", salt) }
show('hash long key') { engine.__bc_crypt('x' * 80, salt) }
show('hash nil key') { engine.__bc_crypt(nil, salt) }
show('hash nil setting') { engine.__bc_crypt('pw', nil) }
show('verify') { engine.__bc_crypt('password', salt) == salt }
show('hash bad setting') { engine.__bc_crypt('pw', '$2a$04$short') }
show('hash 2b') { engine.__bc_crypt('password', engine.__bc_salt('$2b$', 5, salt_input)) }
show('frozen key') { engine.__bc_crypt('frozen'.freeze, salt) }
