r = []
begin
  before_def
rescue NoMethodError
  r << "before_ok"
end

def before_def
  "nope"
end

if ARGV.size == 999
  def cond_def
    1
  end
end

begin
  cond_def
rescue NoMethodError
  r << "cond_ok"
end

def add1(x)
  x + 1
end

r << add1(41)
r << [1, 2, 3].map { |v| add1(v) }
r << before_def
r
