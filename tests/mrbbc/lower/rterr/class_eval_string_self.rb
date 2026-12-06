# class_eval of a String as a self call in a class body (`class_eval %Q{ def x ... }`) raises NotImplementedError when it
# runs, as recv.class_eval(string) does: a closed world has no eval
class Plugin
  %w[a b].each do |att|
    class_eval "def #{att}; @#{att} ||= []; end"
  end
end
:unreached
