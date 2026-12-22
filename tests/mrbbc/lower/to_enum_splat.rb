# to_enum(__callee__, key, *args, **kwargs) of a method without a block (redis-client's scan commands): the splat and the
# keywords are the enumerator's arguments. The .want is CRuby's.
class Keys
  def scan(key, *args, **kwargs, &block)
    return to_enum(__callee__, key, *args, **kwargs) unless block
    yield key
    yield args
    yield kwargs
  end
  alias other scan
  def all(*args)
    return to_enum(:all, *args) unless block_given?
    args.each { |a| yield a }
  end
end
def rows(e)
  out = []
  e.each { |v| out << (v.is_a?(Hash) ? v.to_a : v) }
  out
end
many = (1..20).to_a
failed = begin
  Keys.new.all(*many[0, 3]).next
rescue StandardError => e
  e.message
end
result = [rows(Keys.new.scan("k", 1, 2, count: 2)), rows(Keys.new.other("k")), rows(Keys.new.scan("k", **{})),
          Keys.new.scan("k").next, rows(Keys.new.all), rows(Keys.new.all(*many[0, 13])), failed]
result
