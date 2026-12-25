# Encoding.default_external and default_internal, UTF-8 only
p Encoding.default_external, Encoding.default_internal
Encoding.default_external = Encoding::UTF_8
Encoding.default_internal = "utf-8"
p Encoding.default_external, Encoding.default_internal, Encoding.default_external == "é".encoding, Encoding::UTF_8.to_s
Encoding.default_internal = nil
p Encoding.default_internal, Encoding::BINARY, "a".encode(Encoding.default_external)
begin; Encoding.default_external = nil; rescue ArgumentError => e; p e.message; end
