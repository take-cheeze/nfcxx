# Fused literal interpolation (mrbbc_strcat_lit) and boolean fast path in mrbbc_strcat,
# plus reopening FalseClass#to_s to verify the core_override guard stays sound.
def fmt_key(a, b, c)
  "|a=#{a}|b=#{b}|c=#{c}|u=#{a}"
end

def fmt_utf8(a)
  "日本語=#{a}"
end

r = []
r << fmt_key(true, false, "ok")
r << fmt_key(false, true, 42)
r << (fmt_utf8(true) == "日本語=true")
r << fmt_utf8(false).bytesize

class FalseClass
  def to_s
    "NO"
  end
end

r << fmt_key(true, false, "after")
r << (fmt_utf8(false) == "日本語=NO")
r
