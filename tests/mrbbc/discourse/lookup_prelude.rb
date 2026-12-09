# Namespace fixture for tests/bc2cpp/mrbbc_discourse_lookup.rb. Discourse autoloads SecondFactor from other files;
# the pinned lib/second_factor/auth_manager_result.rb only needs the module to exist (`class SecondFactor::...`).
module SecondFactor
end
