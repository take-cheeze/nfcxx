# The pinned mruby caches the initial map! length; appended elements are not visited.
growing = [1]
growing.map! { |item| growing << 9; item + 1 }
shrinking = [1, 2]
shrinking.map! { |item| shrinking.pop; item.nil? ? "nil" : item + 1 }
result = [growing, shrinking, [].freeze.map! { true }]
result
