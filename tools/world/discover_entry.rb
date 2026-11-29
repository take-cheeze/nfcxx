# frozen_string_literal: true
require_relative 'discover'
options = JSON.parse(ENV.fetch('NFCXX_WORLD_DISCOVERY_CONFIG'), symbolize_names: true)
WorldDiscovery::Recorder.new(**options).run
