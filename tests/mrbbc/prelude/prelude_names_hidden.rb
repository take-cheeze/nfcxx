# the prelude's own __super__ names are in no list of methods
p String.instance_methods(false).grep(/\A__/), String.instance_methods.grep(/__super|__core/), "x".methods.grep(/__super|__core/)
module Keep; def self.a; end; end
p Keep.singleton_methods, Keep.methods(false)
o = Object.new; def o.x; end; p o.singleton_methods
module FileUtils; def self.__super__mine; end; def self.mine; end; end
p FileUtils.singleton_methods.include?(:mine)
