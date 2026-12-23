# Hash's methods on a Hash, a subclass's object, and a merge of several
def t(n) = begin; p [n, yield]; rescue Exception => e; p [n, e.class, e.message]; end
class H < Hash
  alias_method :rw, :[]=
  alias_method :ru, :update
  alias_method :rs, :store
  alias_method :rf, :fetch
  alias_method :rk, :key?
  alias_method :rd, :delete
  alias_method :ra, :assoc
  alias_method :rsel, :select
  alias_method :re, :each
  def initialize(c = nil)
    if c.nil? then super()
    elsif c.respond_to?(:to_hash) then super(); update(c)
    else super(c)
    end
  end
  def self.[](*args) = new.merge!(Hash[*args])
  def ck(k) = Symbol === k ? k.name : k
  def []=(k, v)
    rw(ck(k), v)
  end
  def store(k, v) = rw(ck(k), v)
  def update(*os, &b)
    os.each { |o| o.each_pair { |k, v| k = ck(k); v = b.call(k, self[k], v) if b && key?(k); rw(k, v) } }
    self
  end
  alias_method :merge!, :update
  def key?(k) = super(ck(k))
  alias_method :include?, :key?
  alias_method :has_key?, :key?
  alias_method :member?, :key?
  def [](k) = super(ck(k))
  def assoc(k) = super(ck(k))
  def fetch(k, *e) = super(ck(k), *e)
  def dig(*args)
    args[0] = ck(args[0]) if args.size > 0
    super
  end
  def default(k = (no = true))
    if no then super() else super(ck(k)) end
  end
  def values_at(*ks) = super(*ks.map { |k| ck(k) })
  def fetch_values(*ks, &b) = super(*ks.map { |k| ck(k) }, &b)
  def dup = H.new(self).tap { |n| n.default = default }
  def merge(*hs, &b) = dup.update(*hs, &b)
  def delete(k) = super(ck(k))
  def except(*ks) = dup.tap { |h| ks.each { |k| h.delete(k) } }
  def select(*a, &b)
    return to_enum(:select) unless block_given?
    dup.tap { |h| h.select!(*a, &b) }
  end
  def reject(*a, &b) = dup.tap { |h| h.reject!(*a, &b) }
  def transform_values(&b) = dup.tap { |h| h.transform_values!(&b) }
  def slice(*ks) = self.class.new(super(*ks.map { |k| ck(k) }))
  def compact = dup.tap(&:compact!)
  def to_hash = Hash.new.tap { |h| each { |k, v| h[k] = v } }
end
h = H.new({a: 1, "b" => 2})
t(:h) { h }
t(:aset) { h[:c] = 3; h.store(:d, 4); h }
t(:upd) { h.update({e: 5}, {"f" => 6}); h.size }
t(:updb) { h.update({a: 10}) { |k, o, n| o + n } }
t(:merge) { h.merge({z: 1}).class }
t(:keyq) { [h.key?(:a), h.include?(:zz), h.member?("a"), h.has_key?(:a), h.rk(:a), h.rk("a")] }
t(:aref) { [h[:a], h["a"], h[:nope]] }
t(:dig) { h.dig(:a) }
t(:va) { [h.values_at(:a, :b), h.fetch_values(:a), h.fetch_values(:n) { 0 }] }
t(:assoc) { [h.assoc(:a), h.ra(:a), h.ra("a")] }
t(:del) { [h.delete(:a), h.rd("b"), h.rd("b") { 5 }, h] }
t(:exc) { h.except(:c) }
t(:sel) { [h.select { |k, v| v > 4 }, h.rsel { |k, v| v > 4 }.class] }
t(:rej) { h.reject { |k, v| v > 4 } }
t(:tv) { h.transform_values { |v| v * 2 } }
t(:slice) { h.slice(:c, :d) }
t(:to_hash) { [h.to_hash, h.to_hash.class] }
t(:cls) { [h.is_a?(Hash), h.class, H[:a, 1], H === h, Hash === h] }
t(:ru) { h.ru({k: 1}); h }
t(:ru2) { h.ru({k: 1}, {"c" => 9}) { |k, a, b| a + b }; h }
t(:rs) { h.rs(:s, 1); h.keys }
t(:re) { a = []; h.re { |k, v| a << k }; a }
t(:eq) { [h == h.to_hash, h.to_hash == h, h.eql?(h), h.hash == h.dup.hash] }
t(:dflt) { x = H.new(5); [x[:q], x.default, x.default(:a)] }
t(:map) { h.map { |k, v| v }.sum }
t(:inspect) { h.inspect }
t(:any) { [h.any? { |k, v| v == 1 }, h.sort_by { |k, v| k.to_s }.first, h.min_by { |k, v| v }] }
def t(n) = begin; p [n, yield]; rescue Exception => e; p [n, e.class, e.message]; end
class H < Hash; end
def mk = H.new.tap { |x| x[:a] = 1; x[:b] = 2; x[:c] = nil }
[{a: 1, b: 2, c: nil}, mk].each do |s|
  n = -> { s.dup }
  t(:rej) { x = n.call; [x.reject! { |k, v| v == 1 }, x] }
  t(:rejn) { x = n.call; [x.reject! { |k, v| v == 11 }, x] }
  t(:sel) { x = n.call; [x.select! { |k, v| v == 1 }, x] }
  t(:fil) { x = n.call; [x.filter! { |k, v| v == 1 }, x] }
  t(:keep) { x = n.call; [x.keep_if { |k, v| v == 1 }, x] }
  t(:delif) { x = n.call; [x.delete_if { |k, v| v == 1 }, x] }
  t(:tv) { x = n.call; [x.transform_values!(&:to_s), x] }
  t(:tk) { x = n.call; [x.transform_keys!(&:to_s), x] }
  t(:repl) { x = n.call; [x.replace({q: 1}), x, x.class] }
  t(:default) { x = n.call; x.default = 5; [x[:zz], x.default, x.default_proc] }
  t(:inv) { [s.invert, s.key(2), s.rassoc(2), s.shift, s] }
  t(:upd) { x = n.call; [x.update({b: 1}, {d: 2}), x.update] }
  t(:cbi) { x = n.call.compare_by_identity; [x.compare_by_identity?] }
  t(:anyn) { [s.any?, s.none?, s.count, s.count { |k, v| v }, s.find { |k, v| v == 2 }, s.sum { |k, v| v.to_i }] }
  t(:partition) { s.partition { |k, v| v } }
  t(:gb) { s.group_by { |k, v| v.class } }
  t(:fm) { [s.flat_map { |k, v| [k] }, s.filter_map { |k, v| v }, s.min_by { |k, v| v.to_i }, s.each_with_index.map { |(k, v), i| [k, i] }] }
  t(:store) { x = n.call; [x.store(:z, 1), x.length, x.values_at(:a, :z), x.dig(:a), x.to_a, x.filter { |k, v| v }.class] }
  t(:clr) { x = n.call; [x.clear, x.empty?, x.freeze.frozen?] }
end
def t(n) = begin; p [n, yield]; rescue Exception => e; p [n, e.class, e.message]; end
x = {a: 1}
t(1) { x.merge({b: 1}, {d: 2}) }
t(3) { x.merge({a: 5}) { |k, a, b| [a, b] } }
t(4) { l = [{b: 1}, {d: 2}]; x.merge(*l) }
