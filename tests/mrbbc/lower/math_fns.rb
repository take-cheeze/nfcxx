# Math's one-argument functions and constants of a closed world.
r = [Math.sqrt(16), Math.log2(1024), Math.log2(0.75).floor, Math.log10(1000), Math.exp(0), Math.cbrt(-27), Math.sqrt(2)]
r << Math.sin(0) << Math.atan(1) * 4 << Math::PI << Math::E << Math.log(Math::E) << Math.log2(2**70)
r << (begin; Math.sqrt(-1); rescue => e; e.class.to_s + ": " + e.message; end) << (begin; Math.log(-2); rescue Math::DomainError; 1; end)
r
