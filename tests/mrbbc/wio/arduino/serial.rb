# Serial and exit through the Arduino binding (tests/mrbbc/wio/mrbbc_arduino.c), run by arduino_stubs.c's loop() three
# times (tests/mrbbc/wio/arduino_test.sh). The stubs print each write to the serial port as a C string ([Serial "..."]) and
# feed "hi\n" to Serial.read. The first run leaves with exit!(5) (no ensure clause runs), the second with exit 3 from inside
# a block of a method (the ensure clauses run, no rescue takes it), and the third runs to its end: mrbbc_run_status returns
# MRBBC_RUN_EXIT for the first two, and the loop() goes on.
$pass = ($pass || 0) + 1
Serial.begin(115200)
Serial.println("pass #{$pass}")
[42, -7, 2.5, 1.0e20, "str", :sym, nil, true, false].each do |v|
  Serial.print(v)
  Serial.print("|")
end
Serial.println
n = Serial.println(3.25)
Serial.write(65)
Serial.write(0x142) # the low 8 bits: "B"
w = Serial.write("CD\n")
Serial.println("counts #{n} #{w} #{Serial.print('')}")
got = []
got << Serial.read while Serial.available > 0
Serial.println(got.inspect)
Serial.println(Serial.read)
Serial.flush
begin
  Serial.write(1.5)
rescue TypeError => e
  puts "rescued: #{e.message}"
end
begin
  Serial.println(1, 2)
rescue ArgumentError => e
  puts "rescued: #{e.message}"
end
print "Kernel#print still prints\n"

def step(i, status)
  exit status if i == 1
rescue Exception
  puts "rescued SystemExit (not reached)"
ensure
  puts "ensure #{i}"
end

def leave(status)
  2.times { |i| step(i, status) }
  puts "after the loop (not reached)"
ensure
  puts "ensure of leave"
end

def leave_now(status)
  exit!(status)
ensure
  puts "ensure of exit! (not reached)"
end

case $pass
when 1
  leave_now(5)
when 2
  leave(3)
  puts "after leave (not reached)"
end
[$pass, Serial.available, Serial.read]
