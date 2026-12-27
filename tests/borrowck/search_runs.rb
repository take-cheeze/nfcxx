# How often the search for summaries runs the analysis: search_runs.rb FILE.ir EFFECTS... prints "NAME RUNS SUMMARY" for each function.
checker = File.expand_path('../../scripts/pathb-borrowck.rb', __dir__)
source = File.read(checker)
entry = "rc = main(ARGV)\nexit(rc) if rc != 0\n"
abort "#{checker} does not end in its call of main" unless source.end_with?(entry)
eval(source.delete_suffix(entry), TOPLEVEL_BINDING, checker, 1)

RUNS = Hash.new(0)
class LocalLifetime
  alias run_uncounted run
  def run
    RUNS[@name] += 1
    run_uncounted
  end
end
class SummaryInference
  alias search_uncounted search
  def search(f)
    before = RUNS[bname(f[1])]
    form = search_uncounted(f)
    $stderr.puts "#{bname(f[1])} #{RUNS[bname(f[1])] - before} #{form ? form_text(form) : 'none'}"
    form
  end
end
ir, *effects = ARGV
flags = %w[--assume-calls --lenient-init --heap-use --emitted-only --infer-loan-ends --infer-summaries]
exit main(flags + effects.flat_map { |e| ['--effects', e] } + [ir])
