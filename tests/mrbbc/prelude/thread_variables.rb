# Thread#thread_variable_get and the others: one table for the thread, apart from its fiber-locals (Thread.current[:x])
t = Thread.current
p t.thread_variable_get(:config), t.thread_variable?(:config), t.thread_variables
p t.thread_variable_set(:config, [1])
t["name"] = :fiber_local
p t.thread_variable_get("config"), t.thread_variable?("config"), t.thread_variable_get(:name), t[:config]
t.thread_variable_set("other", false)
p t.thread_variable_get(:other), t.thread_variables
p Fiber.new { Thread.current.thread_variable_get(:config) }.resume
t.thread_variable_set(:config, nil)
p t.thread_variable?(:config), t.thread_variables
begin
  t.thread_variable_get(1)
rescue TypeError => e
  puts e.message
end
