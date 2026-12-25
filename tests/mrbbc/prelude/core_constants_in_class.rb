# The constants of Regexp, Float, File, Process and Math in their own reopened class
class Regexp
  def ml? = options & MULTILINE == MULTILINE
  def self.opts = [IGNORECASE, EXTENDED, const_get(:MULTILINE)]
end
p(/a/m.ml?, /a/.ml?, Regexp.opts, Regexp::MULTILINE)
class Float; def nn = [NAN.nan?, INFINITY, EPSILON, MAX, DIG]; end
p 1.0.nn
class File; def self.s = [SEPARATOR, ALT_SEPARATOR, RDONLY, PATH_SEPARATOR]; end
p File.s
module Process; def self.cm = CLOCK_MONOTONIC.class; end
p Process.cm
module Math; def self.pp1 = PI; end
p Math.pp1
class IO; def self.sk = [SEEK_SET]; end
p IO.sk
class Integer; def mx = (MAX rescue :none); end
p 1.mx
