# A build without mruby-time and mruby-string-ext (run.sh): the entry reads what those gems took away, a hidden class and a
# method a dynamic send and respond_to? find only in a removed gem. Restored, the gem tables are the boot's.
class Probe
  def main_loop
    begin
      Time
      puts 'Time'
    rescue NameError => e
      puts "NameError #{e.message}"
    end
    puts 'ab'.respond_to?(:swapcase)
    name = :swapcase
    begin
      'ab'.send(name)
      puts 'swapcase'
    rescue NoMethodError
      puts 'NoMethodError swapcase'
    end
  end
end
puts 'booting'
Probe.new.main_loop
