# The generated units of run.sh.
case ARGV[0]
when "functions" # many functions: the back end's text
  6000.times do |i|
    puts "int f#{i}(int *p, int n) { int r = 0; for (int i = 0; i < n; i++) { r += p[i] * #{i} + (p[i] ^ n); " \
         "if (r > 100) r = r / 3 + p[0]; else r -= p[i] & 7; } return r; }"
  end
when "members" # member templates in a class template with many instances: each instance has the tokens of the declarations
  # (the parentheses are tokens and nothing else)
  puts "template<int N> struct S {"
  40.times { |i| puts "  template<class T, class U> int #{"(" * 60}m#{i}#{")" * 60}(T a, U b) { return (int)(a + b) + N; }" }
  puts "};", "template<int N> struct I { static int f() { S<N> s; return s.m1(1, 2L) + I<N - 1>::f(); } };", "template<> struct I<0> { static int f() { return 0; } };"
  puts "int r = I<400>::f();"
end
