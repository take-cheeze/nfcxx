# with: scripts/parallel_map.rb
# ParallelMap (scripts/parallel_map.rb): results in the items' order, more items than the queue has numbers for, workers that
# die or cannot send their results, and the block's own error raised here.
require_relative "../../../scripts/parallel_map" unless defined?(ParallelMap)

$stdout.sync = true
p ParallelMap.map((1..20).to_a, 4) { |i| i * i }
p ParallelMap.map((1..20).to_a, 4, here: false, gc: false) { |i| "x" * (i % 3) }.join
p ParallelMap.map([], 4) { |i| i }, ParallelMap.map([7], 4) { |i| i + 1 }, ParallelMap.map([1, 2, 3], 1) { |i| -i }
big = ParallelMap.map((0...10_000).to_a, 3) { |i| i + 1 }
p big.size, big.sum
p ParallelMap.map((0...8).to_a, 8) { |i| "y" * 100_000 }.sum("").size
# a worker that ends without its results: its items are run here
maker = Process.pid
done, missing = ParallelMap.run((0...40).to_a, 4, here: false) do |i|
  exit!(3) if i == 5 && Process.pid != maker
  i
end
p missing.include?(5), done.compact.size + missing.size, missing.all? { |i| done[i].nil? }
p ParallelMap.map((0...40).to_a, 4) { |i| exit!(3) if i == 5 && Process.pid != maker; i }.sum
# results that Marshal cannot send
p ParallelMap.map([1, 2, 3, 4], 2, here: false) { |i| i == 2 ? proc { i } : i }.map { |v| v.is_a?(Proc) ? v.call * 10 : v }
# the block's own error reaches the caller, and no process stays behind
STDERR.reopen(File::NULL)
begin
  ParallelMap.map((0...12).to_a, 4) { |i| raise ArgumentError, "bad #{i}" if i == 7; i }
rescue ArgumentError => e
  p e.message
end
p((Process.wait rescue :none))
