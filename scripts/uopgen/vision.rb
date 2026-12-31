# frozen_string_literal: true
# The Ruby port of the vision front end (docs/notes/uop-vision-ruby.md). A new file of filters is picked up by being in
# vision/filters/.
require_relative "vision/model"
require_relative "vision/host"
Dir[File.join(__dir__, "vision/filters/*.rb")].sort.each { |f| require f }
