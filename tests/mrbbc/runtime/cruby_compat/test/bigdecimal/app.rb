# bigdecimal's C extension (the gem's ext/bigdecimal, unmodified) under CRuby and lowered. The gem's lib/bigdecimal.rb is not
# loaded: the program requires the extension by its feature.
require 'bigdecimal'

# a call no method answers reaches the program's method_missing, whose super is the NoMethodError (a method of BigDecimal:
# the lowering refuses a call of a name no program defines on a receiver of a native class otherwise)
class BigDecimal
  def method_missing(name, *args) = super
end

def show(label)
  value = yield
  puts "#{label}: #{value.is_a?(String) ? value : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

a = BigDecimal('1.5')
b = BigDecimal('0.1')
show('add') { (a + b).to_s }
show('sub') { (a - b).to_s('F') }
show('mul') { (a * b).to_s }
show('div') { BigDecimal('1').div(BigDecimal('3'), 20).to_s }
show('div2') { (BigDecimal('10') / 4).to_s }
show('power') { (BigDecimal('1.1') ** 10).to_s }
show('round') { BigDecimal('2.345').round(2).to_s('F') }
show('floor') { BigDecimal('-2.5').floor }
show('to_f') { BigDecimal('3.25').to_f }
show('to_i') { BigDecimal('12345678901234567890.5').to_i }
show('float coerce') { (BigDecimal('2.5') * 1.5).to_s }
show('int coerce') { (1 + BigDecimal('2.5')).to_s }
show('compare int') { [BigDecimal('2') > 1, BigDecimal('2') == 2, BigDecimal('2') <=> 3] }
show('nan') { BigDecimal('NaN').nan? }
show('infinity') { BigDecimal('-Infinity').infinite? }
show('zero') { [BigDecimal('0').zero?, BigDecimal('-0').sign] }
show('exponent') { BigDecimal('12345.678').exponent }
show('precs') { BigDecimal('1.23456789').precision }
show('bad string') { BigDecimal('1.2.3') }
show('bad string nil') { BigDecimal('abc', exception: false).inspect }
show('sign') { BigDecimal('-3.5').abs.to_s }
show('split') { BigDecimal('-123.45e3').split }
show('hash') { { BigDecimal('1.0') => 1 }[BigDecimal('1')] }
show('sqrt') { BigDecimal('2').sqrt(30).to_s }
show('nomethod') { BigDecimal('1').frobnicate }
