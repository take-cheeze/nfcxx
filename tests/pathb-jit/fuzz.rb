#!/usr/bin/env ruby
# frozen_string_literal: true
#
# A random C program for tests/pathb-jit/fuzz.sh: functions with nested loops whose variables, of every class, live across the rounds, that call
# each other by name and through a table. It has no undefined behaviour and always ends (FUEL).
#   tests/pathb-jit/fuzz.rb SEED > x.c
class Fuzz
  TYPES = ["int", "unsigned", "long", "unsigned long", "double", "float", "unsigned char", "short"].freeze
  FUNCTIONS = 5

  def initialize(seed) = @r = Random.new(seed)
  def pick(a) = a[@r.rand(a.size)]
  def num(range) = @r.rand(range)
  def own(v) = v.reject { |n, _| n.start_with?("i") } # (not the loops' counters)

  def expr(v, d = 2)
    if d.zero? || @r.rand < 0.25
      return @r.rand < 0.85 ? pick(v.map(&:first) + [num(-9..99).to_s]) : "a[#{index(v)}]"
    end
    k = @r.rand
    a = expr(v, d - 1)
    b = expr(v, d - 1)
    if k < 0.6 then "(#{a} #{pick(%w[+ - *])} #{b})"
    elsif k < 0.7 then "(#{a} < #{b})"
    elsif k < 0.8 then "(#{a} ? #{b} : #{expr(v, d - 1)})"
    elsif k < 0.9 then "(I(#{a}) ^ I(#{b}))"
    else "(I(#{a}) >> #{num(0..7)})"
    end
  end

  def index(v) = "I(#{pick(v).first}) & 15"

  def assign(v)
    name, type = pick(own(v))
    %w[double float].include?(type) ? "#{name} = F(#{expr(v)});" : "#{name} = I(#{expr(v)});"
  end

  # Statements in the function F, D blocks deep.
  def body(v, d, f)
    Array.new(num(1..4)) do
      k = @r.rand
      if k < 0.45 then assign(v)
      elsif k < 0.6 then "a[#{index(v)}] = I(#{expr(v)});"
      elsif k < 0.72 && f.positive?
        g = num(0...f)
        "if (fuel > 0) #{pick(own(v)).first} += #{pick(["f#{g}", "tab[#{g}]"])}(I(#{expr(v, 1)}), F(#{expr(v, 1)}), a);"
      elsif k < 0.84 && d.positive? then "if (#{expr(v, 1)}) { #{body(v, d - 1, f)} } else { #{body(v, d - 1, f)} }"
      elsif k < 0.96 && d.positive?
        i = "i#{v.size}"
        first = pick(["", "if ((#{i} & 7) == 5) continue;", "if (I(#{expr(v, 1)}) == 3) break;"])
        "for (int #{i} = 0; #{i} < #{pick([3, 7, 20, 60])} && --fuel > 0; #{i}++) { #{first} #{body(v + [[i, "int"]], d - 1, f)} }"
      else "switch (I(#{expr(v, 1)}) & 3) { case 0: #{assign(v)} break; case 1: #{assign(v)} case 2: #{assign(v)} default: ; }"
      end
    end.join(" ")
  end

  def function(f)
    v = [%w[x long], %w[y double]] + Array.new(num(2..7)) { |k| ["v#{k}", pick(TYPES)] }
    vars = v.drop(2).map { |n, t| "#{t} #{n} = #{num(0..50)};" }.join(" ")
    <<~C
      #{"static " if @local[f]}__attribute__((noinline)) long f#{f}(long x, double y, long *g) {
        long a[16];
        for (int i = 0; i < 16; i++) a[i] = g[i] + i;
        #{vars}
        for (int i9 = 0; i9 < #{pick([5, 30, 100])} && --fuel > 0; i9++) { #{body(v + [%w[i9 int]], 3, f)} }
        for (int i = 0; i < 16; i++) g[i] = a[i] & 0xffff;
        return (#{v.map { |n, _| "I(#{n})" }.join(" + ")}) & 0xffffffL;
      }
    C
  end

  def program
    @local = Array.new(FUNCTIONS) { @r.rand < 0.5 }
    <<~C
      #include <stdio.h>
      static long fuel;
      static long whole(double x) { return x > -1e15 && x < 1e15 ? (long)x : 7; }
      static double small(double x) { return x > -1e12 && x < 1e12 ? x : 1.5; }
      #define I(x) (_Generic((x), double: whole((double)(x)), float: whole((double)(x)), default: (long)(x)) & 0xffffffffL)
      #define F(x) small((double)(x))
      typedef long fn(long, double, long *);
      #{Array.new(FUNCTIONS) { |f| "#{"static " if @local[f]}fn f#{f};" }.join(" ")}
      static fn *tab[] = {#{Array.new(FUNCTIONS) { |f| "f#{f}" }.join(", ")}};
      #{Array.new(FUNCTIONS) { |f| function(f) }.join}
      int main(void) {
        long g[16] = {0};
        unsigned long s = 0;
        for (int k = 0; k < 40; k++)
          for (int f = 0; f < #{FUNCTIONS}; f++) {
            fuel = 4000;
            s = s * 31 + tab[f](k, k * .5, g);
            printf("%lx\\n", s);
          }
        return 0;
      }
    C
  end
end

puts Fuzz.new(Integer(ARGV.fetch(0))).program
