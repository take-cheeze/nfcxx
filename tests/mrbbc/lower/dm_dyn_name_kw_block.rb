# a method defined at run time under a computed name (define_singleton_method("after_#{kind}")), called with keyword
# arguments and with a block: the call is looked up at run time like any program method's
class Cb
  def self.define_kind(kind)
    define_singleton_method("after_#{kind}") do |*args, **opts, &blk|
      [kind, args, opts.keys, opts.values, blk ? blk.call : nil]
    end
  end
  %i[create update].each { |k| define_kind(k) }
end
def hook(model, cb)
  a = model.after_create cb, if: :changed?
  b = model.after_update(1, 2) { 7 }
  c = model.after_create
  [a, b, c]
end
hook(Cb, :x)
