# Fixtures for tests/bc2cpp/mrbbc_discourse_batch3.rb: what the pinned Middleware::DefaultHeaders,
# Middleware::ProcessingRequest and BackupRestore::Factory call outside themselves:
# Hash#except, Rails.application.config, SiteSetting and Set (Set comes from the runtime).
class Hash
  def except(*keys) = reject { |key, _| keys.include?(key) }
end unless {}.respond_to?(:except)

module Rails
  Config = Struct.new(:action_dispatch)
  Application = Struct.new(:config)
  Action = Struct.new(:default_headers)
  def self.application = Application.new(Config.new(Action.new($default_headers)))
end

module SiteSetting
  def self.cross_origin_opener_policy_header = 'same-origin'
end

module BackupRestore
  class Logger
    def initialize(user_id:, client_id:) = (@user_id, @client_id = user_id, client_id)
    def inspect = "Logger(#{@user_id.inspect}, #{@client_id.inspect})"
  end

  class SystemInterface
    def initialize(logger) = @logger = logger
    def inspect = "SystemInterface(#{@logger.inspect})"
  end

  class UploadsRestorer
    def initialize(logger) = @logger = logger
    def inspect = "UploadsRestorer(#{@logger.inspect})"
  end

  class DatabaseRestorer
    def initialize(logger, db) = (@logger, @db = logger, db)
    def inspect = "DatabaseRestorer(#{@logger.inspect}, #{@db})"
  end

  class MetaDataHandler
    def initialize(logger, name, dir) = (@logger, @name, @dir = logger, name, dir)
    def inspect = "MetaDataHandler(#{@logger.inspect}, #{@name}, #{@dir})"
  end

  class BackupFileHandler
    def initialize(logger, name, db, location: nil) = (@logger, @name, @db, @location = logger, name, db, location)
    def inspect = "BackupFileHandler(#{@logger.inspect}, #{@name}, #{@db}, #{@location.inspect})"
  end
end

module Middleware; end
