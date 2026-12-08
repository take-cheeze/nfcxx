# Entry point for tests/bc2cpp/mrbbc_discourse_onpdiff.rb: runs pinned ONPDiff#diff, #short_diff, #paragraph_diff and
# DiffLimitExceeded on inputs passed via ARGV.
mode = ARGV[0]
left = ARGV[1].split('|', -1)
right = ARGV[2].split('|', -1)

def emit_script(items)
  out = []
  items.each do |tok, op|
    out << "#{op}:#{tok}"
  end
  puts out.join("\n")
end

case mode
when 'diff'
  emit_script(ONPDiff.new(left, right).diff)
when 'short_diff'
  emit_script(ONPDiff.new(left, right).short_diff)
when 'paragraph_diff'
  emit_script(ONPDiff.new(left, right).paragraph_diff)
when 'budget'
  factor = ARGV[3].to_i
  begin
    d = ONPDiff.new(left, right, comparison_budget_factor: factor)
    emit_script(d.diff)
    puts "used=#{d.comparisons_used} budget=#{d.comparison_budget}"
  rescue ONPDiff::DiffLimitExceeded => e
    puts "EXCEEDED:#{e.comparisons_used}:#{e.comparison_budget}:#{e.left_size}:#{e.right_size}:#{e.message}"
  end
end
