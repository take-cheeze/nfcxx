# Klass.shared of a Struct.packed class across fork: the records are one memory for the parent and its children, the atomic
# operations lose no update between them, and a dup is the process's own (packed_struct.rb is CRuby's stand-in).
require_relative "../../../tools/mrbbc/packed_struct" unless Struct.respond_to?(:packed)
Work = Struct.packed(next: :u32, done: :u32, sum: :u64, low: :i8, turn: :u8)
Slot = Struct.packed(taken: :u32, value: :i64)

work = Work.shared(2)
slots = Slot.shared(64)
mine = Work.array(1)
copy = work.dup
pids = 4.times.map do |k|
  fork do
    head = work[0]
    while (i = head.fetch_add(:next, 1)) < 400
      head.fetch_add(:sum, i)
      head.fetch_add(:done, 1)
      # a table that all fill: the first one there takes the slot
      s = slots[i % 64]
      s.value = i % 64 * 10 if s.compare_and_set(:taken, 0, k + 1)
      head.fetch_add(:low, i.odd? ? 1 : -1)
      mine[0].sum += 1
      copy[0].sum += 1
    end
    exit!(0)
  end
end
pids.each { |pid| Process.wait(pid) }
puts "next #{work[0].next} done #{work[0].done} sum #{work[0].sum} low #{work[0].low}"
puts "own #{mine[0].sum} #{copy[0].sum}"
puts "slots #{slots.to_a.count { |s| s.taken.between?(1, 4) }} #{slots.to_a.sum(&:value)}"

# two processes in turn, each waiting for the other's store
pid = fork do
  5.times do |i|
    nil until work[1].atomic_get(:turn) == 2 * i + 1
    work[1].sum = work[1].sum * 3 + 1
    work[1].atomic_set(:turn, 2 * i + 2)
  end
  exit!(0)
end
5.times do |i|
  work[1].sum = work[1].sum * 2
  work[1].atomic_set(:turn, 2 * i + 1)
  nil until work[1].atomic_get(:turn) == 2 * i + 2
end
Process.wait(pid)
puts "turns #{work[1].sum} #{work[1].turn}"

# a child's memory goes when the child does, and the parent's stays; many arrays leave no mapping behind
pid = fork { work = slots = nil; GC.start; exit!(0) }
Process.wait(pid)
puts "still #{work[0].next} #{slots[3].value}"
last = 0
300.times { |i| a = Slot.shared(1000); a[999].value = i; last = a[999].value }
GC.start
maps = File.readlines("/proc/self/maps").count { |l| l.include?("/dev/zero") } if File.exist?("/proc/self/maps")
puts "last #{last} #{maps.nil? || maps < 60}"
