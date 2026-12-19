class Set2
  def union(other)
    :mine
  end
end
pats = [/a/, /b+/]
[Regexp.union(pats).source, Regexp.union("x.", /y/).source, Regexp.escape("a.b"), Set2.new.union(1)]
