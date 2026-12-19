module Mixin; end
class A; include Mixin; end
class B < A; end
class C; end
r = [B < A, A < B, A <= A, A < A, B > A, A >= B, B <= Mixin, Mixin < A, A < Mixin, A < C, C <= A, B <=> A, A <=> B, A <=> A, A <=> C, A <=> 3, Mixin <=> B, Object > B, B < Object]
begin; A < 3; rescue TypeError => e; r << e.message; end
r
