# mrbbc_lower --literal-respond-to: respond_to? of a name that is no literal here does not keep the names of methods the program
# only defs (never_asked), and one made at run time is refused
class Row
  def asked
    1
  end
  def never_asked
    2
  end
  private def hidden
    3
  end
end

def field?(obj, name)
  obj.respond_to?(name)
end
r = Row.new
p [field?(r, :asked), field?(r, :missing), field?(r, :hidden), field?(nil, :asked), field?(r, "asked"), r.respond_to?(:hidden, true),
   r.asked]
p field?(r, ["never", "asked"].join("_"))
