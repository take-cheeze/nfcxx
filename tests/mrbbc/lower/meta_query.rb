class MetaQuery
  M = 7
  def m
    1
  end
  private def h
    2
  end
end
s1 = "s"
s2 = "s"
a1 = []
a2 = []
[MetaQuery.method_defined?(:m), MetaQuery.method_defined?(:h), MetaQuery.method_defined?(:x), MetaQuery.method_defined?("m"), MetaQuery.const_defined?(:M), MetaQuery.const_defined?(:X), MetaQuery.const_defined?(:M, false), s1.object_id == s2.object_id, 5.object_id == 5.object_id, nil.object_id == nil.object_id, a1.object_id == a2.object_id]
