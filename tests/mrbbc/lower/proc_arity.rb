# Proc#arity, lambda? and parameters, and Method#arity and parameters: CRuby's rules (a proc's optional parameters do not
# count, a lambda's give -min-1; a rest gives -min-1; a required keyword counts one; a proc lists its parameters as opt;
# a block given as &:name is Symbol#to_proc's lambda, arity -2). The reference is CRuby (proc_arity.want): the pinned
# mruby's Proc#parameters lists a proc's required parameters as req, and it has no Method#parameters.
def m(a, b = 1, *c, d, e:, f: 2, **g, &h) = nil
def n(*, **, &) = nil
def kw_only(k:, j: 1) = nil
def plain(x, y) = nil
def blk_of(&b) = b
def arity_of(&b) = [b.arity, b.lambda?, b.parameters]

procs = [proc {}, proc { || }, proc { |x| }, proc { |x, | }, proc { |x, y| }, proc { |x = 1| }, proc { |x, y = 1| },
         proc { |*a| }, proc { |x, *a| }, proc { |x, *a, y| }, proc { |(a, b)| }, proc { |x, &b| }, proc { |x, k: 1| },
         proc { |x, k:| }, proc { |**o| }]
lambdas = [lambda {}, lambda { |x| }, lambda { |x = 1| }, lambda { |x, y = 1| }, lambda { |*a| }, lambda { |x, *a, y| },
           -> {}, ->(x) {}, ->(x, y = 2) {}, ->(x, k:) {}, ->(k: 1) {}, ->(x, **o) {}]
r = []
r << procs.map { |q| [q.arity, q.lambda?, q.parameters] }
r << lambdas.map { |q| [q.arity, q.lambda?, q.parameters] }
r << [blk_of { |a, b| }.arity, blk_of(&:upcase).arity, blk_of(&:upcase).lambda?, blk_of(&:upcase).parameters]
r << arity_of { |x, y = 1, *z| } << arity_of(&->(q) {})
r << [method(:m).arity, method(:m).parameters]
r << [method(:n).arity, method(:n).parameters]
r << [method(:kw_only).arity, method(:kw_only).parameters, method(:plain).parameters, method(:plain).owner, method(:plain).name]
r << [[].method(:[]).parameters, {}.method(:[]).parameters, method(:plain).to_proc.arity]
r
