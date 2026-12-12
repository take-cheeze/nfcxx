# Stand-ins for the Rails, ActiveSupport and Discourse objects that the pinned content_security_policy/default.rb and
# builder.rb reach. The values come from $csp, which the entry sets for each case. ActionDispatch::ContentSecurityPolicy
# records its calls in order instead of rendering a header, so the directive order and every source are compared exactly.
# These are narrow stand-ins, not the real gems: the whitespace-only blank? and the squish here are the cases the
# builder reaches, and nothing in these files is under test.
$csp = {}
$csp_warnings = []

class String
  def blank?
    strip.empty?
  end

  def present?
    !blank?
  end

  def presence
    blank? ? nil : self
  end

  def starts_with?(prefix)
    start_with?(prefix)
  end

  def squish
    strip.gsub(/[[:space:]]+/, " ")
  end
end

class NilClass
  def blank?
    true
  end

  def present?
    false
  end

  def presence
    nil
  end
end

module SiteSetting
  def self.force_https = $csp[:https]
  def self.content_security_policy_report_uri = $csp[:report_uri]
  def self.content_security_policy_frame_ancestors = $csp[:frame]
  def self.embed_any_origin = $csp[:embed_any]
end

module GlobalSetting
  def self.use_s3? = $csp[:s3]
  def self.s3_cdn_url = $csp[:s3_cdn]
  def self.s3_asset_cdn_url = $csp[:s3_asset]
  def self.cdn_url = $csp[:cdn]
end

module Discourse
  def self.base_path = $csp[:base]
end

class EmbeddableHost
  def self.pluck(_column)
    $csp[:hosts]
  end
end

module URI
  class ParseError < StandardError
  end
end

module Rails
  class CspLogger
    def warn(message)
      $csp_warnings << message
    end
  end

  def self.logger = $csp_logger
end

$csp_logger = Rails::CspLogger.new

module ActionDispatch
  class ContentSecurityPolicy
    def initialize
      @calls = []
    end

    def upgrade_insecure_requests(*sources) = record(:upgrade_insecure_requests, sources)
    def base_uri(*sources) = record(:base_uri, sources)
    def object_src(*sources) = record(:object_src, sources)
    def script_src(*sources) = record(:script_src, sources)
    def worker_src(*sources) = record(:worker_src, sources)
    def frame_ancestors(*sources) = record(:frame_ancestors, sources)
    def manifest_src(*sources) = record(:manifest_src, sources)
    def report_uri(*sources) = record(:report_uri, sources)

    def build
      @calls
    end

    private

    def record(name, sources)
      @calls << [name, sources]
    end
  end
end
