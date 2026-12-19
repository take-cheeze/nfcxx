- mrbbc lowering: a private method called as `self.x = value` (or with any computed arguments, such as
  `self.x = a * 2` or `self.x = c ? a : b`) no longer raises NoMethodError
  (`tests/mrbbc/lower/private_self_forms.rb`).
