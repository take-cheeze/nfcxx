# class_variable_get of a name without @@ (mrbbc_cvar_call): CRuby's NameError (the pinned mruby has no class_variable_get)
class Conf
  @@level = 1
  def self.get(name) = class_variable_get(name)
end
Conf.get(:@@level) + Conf.get(:level)
