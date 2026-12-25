p STDOUT.tty?, $stderr.isatty, File.open(__FILE__) { |f| f.tty? }
class Tt
  def tty? = :mine
end
p Tt.new.tty?
