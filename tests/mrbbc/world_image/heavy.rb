# A boot that computes (tests/mrbbc/world_image/run.sh's startup timing): tables built by long loops, then a short entry.
class Tables
  def self.collatz(n)
    steps = 0
    while n != 1
      n = n.even? ? n / 2 : 3 * n + 1
      steps += 1
    end
    steps
  end

  LONGEST = (1..60_000).map { |i| collatz(i) }.each_slice(1000).map(&:max)
  NAMES = (0...2000).map { |i| "name#{i}" }
  INDEX = NAMES.each_with_index.to_h
end

class App
  def run(k) = puts(Tables::LONGEST.max, Tables::INDEX["name#{k}"], Tables::NAMES.size)
end

App.new.run(42)
