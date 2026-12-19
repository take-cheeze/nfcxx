# --closed-consts: a read at load time before its definition raises NameError (it stays a lookup); a constant assigned twice
# stays a lookup and is read as the latest value; an immediate, false and nil constants and a constant of a reopened class are read.
$r = []
begin
  X0
rescue NameError
  $r << :undef
end
X0 = 7
$r << X0
def read_x = X1
X1 = 1
$r << read_x
X1 = 2
$r << read_x
F1 = false
def read_f = F1
$r << read_f
N1 = nil
T1 = true
$r << [read_f, N1, T1]
class A
  K = 10
  def self.k = K
end
class A
  $r << self.k
  begin
    NOPE
  rescue NameError
    $r << :nope
  end
  begin
    LATE
  rescue NameError
    $r << :late_undef
  end
  LATE = :late
  $r << LATE
end
$r
