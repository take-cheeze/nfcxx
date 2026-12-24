# frozen_string_literal: true

p SecondFactor::AuthManager.new.name, SecondFactor::Actions::Base.new.limit, Workflows::Policy::CanManage.new.ok?, Named::Part::KIND
p [SecondFactor, SecondFactor::Actions, Workflows, Workflows::Policy, Named].map { |c| [c, c.class] }
