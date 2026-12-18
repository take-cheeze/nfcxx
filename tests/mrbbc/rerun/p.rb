# A program run again in one process (mrbbc_run_status on the same mrb_irep_0), with a constant its host defined before
# the first run: the second run finds the same constants and symbols.
module Foo
  class Bar
    def get = [HOSTK, :alpha, LIMITX]
  end
end
LIMITX = 3 unless defined?(LIMITX)
puts Foo::Bar.new.get.inspect
