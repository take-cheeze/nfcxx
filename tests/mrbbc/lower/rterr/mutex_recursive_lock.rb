m = Mutex.new
m.synchronize { m.lock }
