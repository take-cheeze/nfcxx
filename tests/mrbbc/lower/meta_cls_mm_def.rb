class C; def method_missing(n, *a) = "mm:#{n}"; def respond_to_missing?(n, p = false) = true; end
C.new.zzz
