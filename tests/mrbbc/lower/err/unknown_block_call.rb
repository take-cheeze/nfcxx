# A block call of a name no method answers stays refused without a method_missing.
class X; end
X.new.zork(1) { |s| s }
