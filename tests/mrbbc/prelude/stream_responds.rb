# frozen_string_literal: true

# respond_to? and path of the standard streams (Logger::LogDevice#set_dev)
class X; def write(a) = 1; end
def f(log) = [log.respond_to?(:write), log.respond_to?(:close), log.respond_to?(:path), log.respond_to?(:sync=), log.respond_to?(:fileno), log.respond_to?(:zork)]
p f(STDOUT), f(File), f($stderr)
p STDOUT.path, $stderr.path, STDIN.path
p caller_locations(0).first.path.class
