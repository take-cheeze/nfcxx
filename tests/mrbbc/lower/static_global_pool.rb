class GLogger
  def tag
    "logger"
  end
end

class GOther
  def tag
    "other"
  end
end

$g_static = GLogger.new

def read_static
  $g_static.tag
end

def read_changed
  $g_changed.tag
end

r = [read_static]
$g_changed = GLogger.new
r << read_changed
$g_changed = GOther.new
r << read_changed
r
