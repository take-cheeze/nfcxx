class RemTest
  def foo
    10
  end
  remove_method :foo
end

class String
  def reencode!
    encode!("ASCII-8BIT", "UTF-8", invalid: :replace)
    encode!("UTF-8", "ASCII-8BIT")
  end
end

r = RemTest.new
ok_rem = !r.respond_to?(:foo)
s = +"hi"
[ok_rem, s.reencode!]
