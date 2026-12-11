# Symbol#downcase, #upcase and #capitalize give symbols (Discourse's ThemeSettingsManager.create downcases the
# type's symbol from ThemeSetting.types.invert)
types = { integer: 0, Float: 1, list_Type: 2 }
r = types.keys.map { |k| [k.downcase, k.upcase, k.capitalize] }
r << types.invert[1].downcase.to_s.capitalize
r << :abc.upcase.equal?(:ABC)
r
