# shims: 0
# refused: secret is a private native (the table's visibility), so the send is dispatched and the lookup raises NoMethodError
class Vec
end
Vec.new.secret
