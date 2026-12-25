# Process, Marshal, GC, ObjectSpace and other classes of the runtime reopened: what they had stays
class Thread; def zork = 1; end
p Thread.current.zork
module Process; def self.zork = 2; end
p Process.zork, Process.pid > 0
class Random; def self.zork = 3; end
p Random.zork, Random.rand(1)
module Marshal; def self.zork = 4; end
p Marshal.zork, Marshal.respond_to?(:dump)
class Queue; def zork = 5; end
p Queue.new.zork
module ObjectSpace; def self.zork = 6; end
p ObjectSpace.zork
class Mutex; def zork = 7; end
p Mutex.new.zork
module GC; def self.zork = 8; end
p GC.zork, GC.start
