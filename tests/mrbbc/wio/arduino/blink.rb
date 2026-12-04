# A blink sketch through the Arduino binding (tests/mrbbc/wio/mrbbc_arduino.c), run by arduino_stubs.c's loop() three
# times (tests/mrbbc/wio/arduino_test.sh). The globals live on between the runs. The first run's error and the third's are
# not rescued: mrbbc_run_status hands them to the loop(), which goes on.
class LevelError < StandardError; end

$pass = ($pass || 0) + 1
pinMode(LED_BUILTIN, OUTPUT)
pinMode(2, INPUT_PULLUP)
2.times do
  digitalWrite(LED_BUILTIN, HIGH)
  delay(250)
  digitalWrite(LED_BUILTIN, LOW)
  delay(250)
end
puts "button #{digitalRead(2) == HIGH ? 'up' : 'down'}"
level = analogRead(0)
Arduino.analogWrite(3, level / 4)
puts "pass #{$pass}: #{millis} ms, #{micros} us, A0 #{level}"
begin
  digitalWrite(LED_BUILTIN, "on")
rescue TypeError => e
  puts "rescued: #{e.message}"
end
case $pass
when 1 then raise LevelError, "a bad level"
when 3 then Arduino.delay
end
[Arduino::LED_BUILTIN, Arduino.digitalRead(LED_BUILTIN), Arduino.millis]
