def f
  1
end
@tag = :top
[self, self.class, is_a?(Object), kind_of?(Object), respond_to?(:f), frozen?, @tag, :"top tag"]
