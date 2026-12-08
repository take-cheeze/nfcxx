out = []
h = SecureRandom.hex
out << [h.bytesize, /\A[0-9a-f]{32}\z/.match?(h)]
h8 = SecureRandom.hex(8)
out << [h8.bytesize, /\A[0-9a-f]{16}\z/.match?(h8), SecureRandom.hex(0)]

rb = SecureRandom.random_bytes(12)
out << [rb.bytesize, rb.encoding.name]

b64 = SecureRandom.base64(9)
out << [b64.bytesize, Base64.strict_decode64(b64).bytesize]

ub64 = SecureRandom.urlsafe_base64(10)
ub64_p = SecureRandom.urlsafe_base64(10, true)
out << [ub64.include?("="), ub64_p.end_with?("=="), Base64.urlsafe_decode64(ub64).bytesize]

an = SecureRandom.alphanumeric(20)
an_c = SecureRandom.alphanumeric(10, chars: %w[a b c])
an_s = SecureRandom.alphanumeric(8, chars: %w[0 1])
out << [an.bytesize, /\A[0-9A-Za-z]{20}\z/.match?(an)]
out << [an_c.bytesize, /\A[abc]{10}\z/.match?(an_c)]
out << [an_s.bytesize, /\A[01]{8}\z/.match?(an_s)]

u = SecureRandom.uuid
out << [u.bytesize, /\A[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}\z/.match?(u)]

r0 = SecureRandom.random_number
r10 = SecureRandom.random_number(10)
rf = SecureRandom.random_number(2.5)
rr = SecureRandom.random_number(5..8)
out << [r0 >= 0.0 && r0 < 1.0, r10.is_a?(Integer) && r10 >= 0 && r10 < 10,
        rf >= 0.0 && rf < 2.5, rr >= 5 && rr <= 8]
out
