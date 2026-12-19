$global_set = 1
$global_nil = nil
[defined?($global_set), defined?($global_nil), defined?($global_never), global_variables.include?(:$global_set)]
