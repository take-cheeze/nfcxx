# ed25519's ref10 extension (unmodified; not its Ruby part), under CRuby and lowered
module Ed25519
end
require 'ed25519_ref10'
seed = '0123456789abcdef0123456789abcdef'
pair = Ed25519::Provider::Ref10.create_keypair(seed)
p pair.bytesize, pair.bytes.first(8)
sig = Ed25519::Provider::Ref10.sign(pair, 'message')
p sig.bytesize, sig.bytes.first(8)
pub = pair.byteslice(32, 32)
p Ed25519::Provider::Ref10.verify(pub, sig, 'message')
p Ed25519::Provider::Ref10.verify(pub, sig, 'other')
