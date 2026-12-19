# A constant read before its definition raises NameError, and a later assignment is seen by every reader (STATIC_CONST slots).
$r = []
def read_x = X1
begin
  read_x
rescue NameError
  $r << :undef
end
X1 = 1
$r << read_x
X1 = 2
$r << read_x
F1 = false
def read_f = F1
$r << read_f
F1 = 5
$r << read_f
F1 = nil
$r << read_f
class A
  K = 10
  def self.k = K
end
class A
  $r << self.k
  K = 11
  $r << self.k
  begin
    NOPE
  rescue NameError
    $r << :nope
  end
end
module Late
  def self.get = LATE_VALUE
end
begin
  Late.get
rescue NameError
  $r << :late_undef
end
LATE_VALUE = :late
$r << Late.get
$r
