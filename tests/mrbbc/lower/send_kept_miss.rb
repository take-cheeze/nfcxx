# KEPT_MISS (mrbrt.c): a send site that keeps "this core class has no program method of the name" takes the builtin for the
# next plain value of the class, and nothing else: a subclass's instance, another class's value, a program object and a
# method defined later each take the lookup again.
class Bytes
  def initialize(s)
    @s = s
  end

  def getbyte(i)
    1000 + @s.getbyte(i)
  end

  def size
    -1
  end
end

class Loud < String
  def getbyte(i)
    2000 + self[i].ord
  end
end

class Wide < Array
  def size
    500 + length
  end
end

def byte(s, i)
  s.getbyte(i)
end

def count(v)
  v.size
end

out = []
3.times { out << byte("abc", 1) }
out << byte(Loud.new("abc"), 1)
out << byte("abd", 2)
out << byte(Bytes.new("abc"), 0)
out << byte("abc", 0)
3.times { out << count([1, 2]) }
out << count(Wide.new.push(1, 2, 3))
out << count({ 1 => 2 })
out << count("four")
out << count(Bytes.new("x"))
out << count([1])
class String
  def getbyte(i)
    -i
  end
end
out << byte("abc", 2)
out << byte(Loud.new("abc"), 2)
class Array
  def size
    77
  end
end
out << count([1, 2])
out << count(Wide.new.push(1))
out.join(",")
