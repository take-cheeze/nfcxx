# bigdecimal 4.1.4 (the version of the ActiveRecord boot's gem list) as a program requires it: `require 'bigdecimal/util'` runs the
# gem's own lib/bigdecimal/util.rb and lib/bigdecimal.rb (compiled into the program, inline), whose `require 'bigdecimal.so'`
# loads the real C extension (ext/bigdecimal, unmodified) through the CRuby layer. What ActiveModel::Type::Decimal and
# ActiveSupport's number helpers call: BigDecimal(), to_d, to_s('F'), round, and the arithmetic.
require 'bigdecimal'
require 'bigdecimal/util'

def show(label)
  value = yield
  puts "#{label}: #{value.is_a?(String) ? value : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message.tr('`', "'")}"
end

a = BigDecimal('1.5')
b = BigDecimal('0.1')
show('add sub mul') { [(a + b).to_s, (a - b).to_s('F'), (a * b).to_s] }
show('div') { [BigDecimal('1').div(BigDecimal('3'), 20).to_s, (BigDecimal('10') / 4).to_s('F')] }
show('power') { (BigDecimal('1.1') ** 10).to_s('F') }
show('round floor ceil') { [BigDecimal('2.345').round(2).to_s('F'), BigDecimal('-2.5').floor, BigDecimal('2.1').ceil] }
show('to_f to_i') { [BigDecimal('3.25').to_f, BigDecimal('12345678901234567890.5').to_i] }
show('coerce') { [(BigDecimal('2.5') * 1.5).to_s, (1 + BigDecimal('2.5')).to_s] }
show('compare') { [BigDecimal('2') > 1, BigDecimal('2') == 2, BigDecimal('2') <=> 3, [BigDecimal('3'), BigDecimal('1')].max.to_s] }
show('special') { [BigDecimal('NaN').nan?, BigDecimal('-Infinity').infinite?, BigDecimal('0').zero?] }
show('util to_d') { ['1.25'.to_d.to_s('F'), 3.to_d.to_s, 0.5.to_d.to_s('F'), '12abc'.to_d.to_s, nil.to_d.to_s] }
show('util to_digits') { [BigDecimal('12.50').to_digits, 7.to_d.to_digits] }
show('Float to_d precision') { 0.1.to_d.to_s('F') }
show('round half even') { [BigDecimal('2.5').round(0, half: :even).to_i, BigDecimal('3.5').round(0, half: :even).to_i, BigDecimal('2.5').round(0, half: :up).to_i] }
show('sqrt') { BigDecimal('2').sqrt(20).round(15).to_s('F') }
show('to_s variants') { [BigDecimal('1234.5678').to_s('3F'), BigDecimal('1234.5678').to_s('+F'), BigDecimal('0.00012').to_s] }
show('bad') { BigDecimal('1.2.3') }
