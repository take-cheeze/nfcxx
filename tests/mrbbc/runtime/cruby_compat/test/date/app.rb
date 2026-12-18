# date's C extension (the gem's ext/date, unmodified) under CRuby and lowered. The gem's Ruby part (lib/date.rb) is not loaded:
# the extension needs none of it, and its Init reads only what the C API gives.
#
# Rational stand-in: the mrbbc runtime has no Rational class, and Init_date_core builds Rational(1, 2) (half_days_in_day). The
# layer's rb_rational_new and rb_Rational call Kernel#Rational, which this block defines (module_function, so that
# Kernel.Rational is the same method) with a normalized numerator/denominator, the arithmetic date's C code does through rb_funcall
# (+ - * / <=> == coerce floor), and to_s "n/d" as CRuby's Rational. CRuby has its own Rational, so this block is not defined there.
unless defined?(Rational)
  class Rational < Numeric
    attr_reader :numerator, :denominator

    def self.__norm(n, d)
      raise ZeroDivisionError, 'divided by 0' if d == 0
      if d < 0
        n = -n
        d = -d
      end
      a = n.abs
      b = d
      while b != 0
        a, b = b, a % b
      end
      new(n / a, d / a)
    end

    def initialize(n, d)
      @numerator = n
      @denominator = d
    end

    def self.__parts(x)
      return [x.numerator, x.denominator] if x.is_a?(Rational)
      raise TypeError, "#{x.class} can't be coerced into Rational" unless x.is_a?(Integer)
      [x, 1]
    end

    def +(o)
      return to_f + o if o.is_a?(Float)
      n2, d2 = Rational.__parts(o)
      Rational.__norm(@numerator * d2 + n2 * @denominator, @denominator * d2)
    end

    def -(o)
      return to_f - o if o.is_a?(Float)
      n2, d2 = Rational.__parts(o)
      Rational.__norm(@numerator * d2 - n2 * @denominator, @denominator * d2)
    end

    def *(o)
      return to_f * o if o.is_a?(Float)
      n2, d2 = Rational.__parts(o)
      Rational.__norm(@numerator * n2, @denominator * d2)
    end

    def /(o)
      return to_f / o if o.is_a?(Float)
      n2, d2 = Rational.__parts(o)
      Rational.__norm(@numerator * d2, @denominator * n2)
    end

    def %(o)
      self - o * (self / o).floor
    end

    def -@
      Rational.__norm(-@numerator, @denominator)
    end

    def to_i
      q = numerator.abs / denominator
      numerator < 0 ? -q : q
    end

    def to_f = numerator.to_f / denominator

    def <=>(o)
      return to_f <=> o if o.is_a?(Float)
      return nil unless o.is_a?(Integer) || o.is_a?(Rational)
      n2, d2 = Rational.__parts(o)
      (@numerator * d2) <=> (n2 * @denominator)
    end

    def ==(o)
      return to_f == o if o.is_a?(Float)
      return false unless o.is_a?(Integer) || o.is_a?(Rational)
      (self <=> o) == 0
    end

    # Numeric's Comparable operators and the division names date's C code calls (quo, div)
    def <(o)
      (self <=> o) < 0
    end

    def >(o)
      (self <=> o) > 0
    end

    def <=(o)
      (self <=> o) <= 0
    end

    def >=(o)
      (self <=> o) >= 0
    end

    def quo(o)
      self / o
    end

    def div(o)
      (self / o).floor
    end

    def eql?(o)
      o.is_a?(Rational) && self == o
    end

    def hash
      [@numerator, @denominator].hash
    end

    def coerce(o)
      return [o, to_f] if o.is_a?(Float)
      n, d = Rational.__parts(o)
      [Rational.__norm(n, d), self]
    end

    def zero?
      @numerator == 0
    end

    def negative?
      @numerator < 0
    end

    def positive?
      @numerator > 0
    end

    def abs
      @numerator < 0 ? -self : self
    end

    def to_i
      @numerator < 0 ? -((-@numerator) / @denominator) : @numerator / @denominator
    end

    def to_f
      @numerator.to_f / @denominator.to_f
    end

    def floor
      @numerator / @denominator
    end

    def ceil
      -((-@numerator) / @denominator)
    end

    def truncate
      to_i
    end

    def round
      (abs + Rational.__norm(1, 2)).floor * (@numerator < 0 ? -1 : 1)
    end

    def to_r
      self
    end

    def to_s
      "#{@numerator}/#{@denominator}"
    end

    def inspect
      "(#{to_s})"
    end
  end

  module Kernel
    module_function

    def Rational(a, b = 1)
      n1, d1 = Rational.__parts(a)
      n2, d2 = Rational.__parts(b)
      Rational.__norm(n1 * d2, d1 * n2)
    end
  end
end

require 'date_core'

# Comparable stand-in: Init includes Comparable into Date. The runtime's Comparable gives a program class its operators from the
# program's own <=> (not from a native one), so Date's < > <= >= == between? are defined here when Date has none. CRuby's Date
# has them (through Comparable), so this block is not defined there.
unless Date.method_defined?(:between?)
  class Date
    def <(other)
      (self <=> other) < 0
    end

    def >(other)
      (self <=> other) > 0
    end

    def <=(other)
      (self <=> other) <= 0
    end

    def >=(other)
      (self <=> other) >= 0
    end

    def ==(other)
      other.is_a?(Date) && (self <=> other) == 0
    end

    def between?(min, max)
      self >= min && self <= max
    end
  end
end

def show(label)
  value = yield
  puts "#{label}: #{value.is_a?(String) ? value.b.inspect : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

# Date: the civil and julian day numbers, the string forms, and the day arithmetic (the results are Dates or Integers)
d = Date.new(2001, 2, 3)
show('to_s') { d.to_s }
show('jd') { d.jd }
show('mjd') { d.mjd }
show('year month day wday yday') { [d.year, d.month, d.day, d.wday, d.yday] }
show('leap? 2000 2100 2001') { [Date.leap?(2000), Date.leap?(2100), Date.leap?(2001)] }
show('valid_date?') { [Date.valid_date?(2001, 2, 29), Date.valid_date?(2000, 2, 29)] }
show('+ 30') { (d + 30).to_s }
show('- 3') { (d - 3).to_s }
show('>> 1 and << 2') { [(d >> 1).to_s, (d << 2).to_s] }
show('next_day next_month') { [d.next_day.to_s, d.next_month(11).to_s] }
show('difference in days') { (Date.new(2001, 3, 1) - d).to_i }
show('ajd floor') { d.ajd.floor }
show('jd of Date.jd') { Date.jd(2451944).to_s }
show('strftime') { d.strftime('%Y/%m/%d %a %b %j %U') }
show('iso8601 and httpdate') { [d.iso8601, d.httpdate] }
show('cweek') { [d.cwyear, d.cweek, d.cwday] }
show('upto') { Date.new(2001, 2, 27).upto(Date.new(2001, 3, 2)).map(&:day) }
show('<=> and ===') { [d <=> Date.new(2001, 2, 4), d == Date.new(2001, 2, 3)] }
show('comparison operators') { [d < Date.new(2001, 2, 4), d > Date.new(2001, 2, 4), d.between?(Date.new(2001, 1, 1), Date.new(2001, 12, 31))] }
show('Date.parse') { Date.parse('2001-02-03').to_s }
show('Date.parse month name') { Date.parse('3 Feb 2001').to_s }
show('Date.strptime') { Date.strptime('03/02/2001', '%d/%m/%Y').to_s }
show('Date.iso8601') { Date.iso8601('2001-W05-6').to_s }
show('invalid parse') { Date.parse('not a date') }

# DateTime: the offset and the fraction are Rationals (the stand-in here, CRuby's there): only the strings and the integers are shown
dt = DateTime.new(2001, 2, 3, 4, 5, 6, '+7')
show('datetime to_s') { dt.to_s }
show('datetime hour min sec offset') { [dt.hour, dt.min, dt.sec, dt.offset.to_i] }
show('datetime + 1/2 day') { (dt + Rational(1, 2)).to_s }
show('datetime parse fraction') { DateTime.parse('2001-02-03T04:05:06.5+07:00').sec_fraction.to_s }
show('datetime jd') { DateTime.jd(2451944, 12, 0).to_s }
show('datetime strftime') { dt.strftime('%H:%M:%S %z') }
