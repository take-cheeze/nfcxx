# An error that no rescue takes leaves through two ensures (several_ensures) and the main program's ensure: each clause runs,
# innermost first (on stderr, before the error's line), and the error is the program's uncaught error.
def f
  begin
    begin
      [1, 2].fetch(7)
    ensure
      $stderr.puts "inner"
    end
  ensure
    $stderr.puts "outer"
  end
end
begin
  f
ensure
  $stderr.puts "main"
end
