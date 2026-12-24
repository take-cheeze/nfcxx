# The work of the checker on a function grows with its size and not with the square of it: twice the locals (each with a loan, a
# branch and a drop flag) may run at most 2.7 times the lines of Ruby. Lines are counted, not time, so the result does not vary.
def module_text(n)
  slots = (0...n).map { |i| "(slot \"s#{i}\" (struct \"S\") 8 4) (slot \"p#{i}\" (ptr (struct \"S\")) 8 8)" }.join(' ')
  body = (0...n).map do |i|
    "(decl $\"s#{i}\" val) (store int $\"s#{i}\" (const int 0)) (store int (offset $\"s#{i}\" 4) (const int 0)) (decl $\"p#{i}\" ref)\n" \
    "(let %#{i + 1} (ptr (struct \"S\")) (borrow (ptr (struct \"S\")) \"L#{i}\" exclusive $\"s#{i}\"))\n" \
    "(store (ptr (struct \"S\")) $\"p#{i}\" (null (ptr (struct \"S\"))))\n" \
    "(if %0 (then (store (ptr (struct \"S\")) $\"p#{i}\" %#{i + 1})))\n"
  end
  "(ir-module \"scaling\" (layout (pointer 8) (int 4)))\n" \
  "(borrow-layout (struct \"S\") 8 4 (field \"x\" 0 int) (field \"y\" 4 int))\n" \
  "(function \"f\" (ret void) (params (param %0 \"c\" bool)) #{slots} (infer-intact) (decl %0 param)\n#{body.join}(return))\n"
end

require 'tempfile'
load_path = File.expand_path('../../scripts/pathb-borrowck.rb', __dir__)
code = File.read(load_path).sub(/^rc = main\(ARGV\)$.*\z/m, '')
eval(code, TOPLEVEL_BINDING, load_path)

def lines_run(n)
  Tempfile.create(['scaling', '.ir']) do |f|
    f.write(module_text(n))
    f.flush
    lines = 0
    out = $stdout
    $stdout = StringIO.new
    trace = TracePoint.new(:line) { lines += 1 }
    rc = trace.enable { main(['--infer-loan-ends', '--infer-summaries', f.path]) }
    text = $stdout.string
    $stdout = out
    abort "FAIL scaling: exit #{rc}\n#{text}" unless rc == 0
    lines
  end
end

require 'stringio'
small = lines_run(40)
large = lines_run(80)
ratio = large.to_f / small
abort format('FAIL scaling: %d lines for 40 locals, %d for 80 (x%.2f, at most x2.7)', small, large, ratio) if ratio > 2.7
puts format('ok   scaling (x%.2f)', ratio)
