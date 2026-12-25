# frozen_string_literal: true

module SecondFactor::Actions
  class Base
    def limit = SecondFactor::AuthManager::LIMIT
  end
end
