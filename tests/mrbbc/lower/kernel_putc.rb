# Kernel#putc as a self call (Discourse's file_store/to_s3_migration.rb and discourse_dev/record.rb progress dots): a
# String's first character, an Integer's low byte; the value is the argument.
class Progress
  def run(n)
    n.times { |i| putc "." if i.even? }
    putc "ab"
    putc ""
    putc 65
    putc 321
    putc "é!"
    putc 10
  end
end
[Progress.new.run(5), putc("X"), putc(66)]
