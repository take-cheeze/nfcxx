# Entry point for tests/bc2cpp/mrbbc_discourse_batch4.rb: the pinned xml_cleaner.rb, email/poller.rb,
# admin_dashboard/reports/resolved_report.rb, seed_data/admin_dashboard_sections.rb, json_api_kit/adapter/definition.rb,
# and theme_store/directory_importer.rb, with batch4_fixtures.rb.
#
#   GROUP  one of xml, poller, resolved, sections, definition, importer;  ROOT  a scratch directory the driver prepared
$root = ARGV[1]
$temp_folder = "#{$root}/temp"

def attempt
  yield
rescue StandardError, NotImplementedError => e
  "#{e.class}: #{e.message}"
end

case ARGV[0]
when 'xml'
  pattern = XmlCleaner::INVALID_CHARACTERS
  ["plain", "tab\tok", "nul\u0000x", "bell\u0007", "emoji \u{1F600}", "bad\uFFFEend", "lf\ncr\r", "\u0001\u0002", "日本語", ""].each do |text|
    puts text.gsub(pattern, '?').bytes.inspect, text.match?(pattern)
  end
  puts "a\u0000b\u0001c".gsub(XmlCleaner::INVALID_CHARACTERS, '').bytes.inspect
when 'poller'
  poller = Email::Poller.new
  puts poller.enabled?
  puts attempt { poller.poll_mailbox(-> {}) }
when 'resolved'
  report = AdminDashboard::Reports::ResolvedReport.new(
    source: :core, identifier: 'users', title: 'Users', description: 'd', label: 'l', url: '/u'
  )
  puts report.key, report.title, report.to_h.to_a.inspect
  other = AdminDashboard::Reports::ResolvedReport.new(
    source: :plugin, identifier: 'x', title: 'X', description: nil, label: nil, url: nil
  )
  puts other.key, other.to_h.to_a.inspect, report == other
  puts report.with(identifier: 'topics').key
when 'sections'
  SeedData::AdminDashboardSections.create
  puts AdminDashboardSection::ROWS.map { |r| [r.section_id, r.position, r.visible] }.inspect
  AdminDashboardSection::ROWS.pop
  SeedData::AdminDashboardSections.create
  puts AdminDashboardSection::ROWS.map { |r| [r.section_id, r.position, r.visible] }.inspect
when 'definition'
  definition = JsonApiKit::Adapter::Definition.new(%w[a b])
  puts definition.valid_cursor?('x'), JsonApiKit::Adapter::Definition.required_owner_fields(:n, owner_resource: 1).inspect
when 'importer'
  importer = ThemeStore::DirectoryImporter.new("#{$root}/theme")
  importer.import!
  puts Dir.glob('*', base: "#{$root}/temp").sort.inspect
  puts Dir.glob('*', base: "#{$root}/temp/assets").sort.inspect
  puts File.read("#{$root}/temp/about.json")
end
