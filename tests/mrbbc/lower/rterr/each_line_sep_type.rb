# each_line of a separator that is not a String (CRuby's TypeError; the pinned mruby's has no message)
"a\nb".each_line(3) { |l| l }
