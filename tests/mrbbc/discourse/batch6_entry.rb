# Entry point for tests/bc2cpp/mrbbc_discourse_batch6.rb: the pinned seed_data/admin_dashboard_reports.rb,
# admin_dashboard/reports/mounter.rb, email_templates_finder.rb, reviewable/editable_fields.rb and sidekiq_logster_reporter.rb,
# with batch6_fixtures.rb.
#
#   GROUP  one of seed, mounter, templates, editable, sidekiq
def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

def rows = AdminDashboardReport::ROWS.map { |r| [r.source, r.identifier] }.inspect

case ARGV[0]
when 'seed'
  SeedData::AdminDashboardReports.create
  puts rows, SiteSetting.admin_dashboard_reports_seeded
  AdminDashboardReport::ROWS.clear
  SeedData::AdminDashboardReports.create
  puts rows
when 'mounter'
  mounter = AdminDashboard::Reports::Mounter
  puts mounter.mount(source: 'core', identifier: 'users', guardian: :admin).identifier
  puts mounter.mount(source: 'core', identifier: 'users', guardian: :admin).equal?(AdminDashboardReport.find_by(source: 'core', identifier: 'users'))
  puts attempt { mounter.mount(source: 'plugin', identifier: 'x', guardian: :admin) }
  puts attempt { mounter.mount(source: 'core', identifier: 'secret', guardian: :admin) }
  puts attempt { mounter.mount(source: 'core', identifier: 'users', guardian: :nobody) }
  mounter.mount(source: 'core', identifier: 'topics', guardian: :admin)
  puts rows
  AdminDashboardReport.create!(source: 'core', identifier: 'extra')
  puts attempt { mounter.mount(source: 'core', identifier: 'topics', guardian: :admin).identifier }
  puts mounter.unmount(source: 'core', identifier: 'extra'), rows
  puts mounter::CapReached.ancestors.first(2).inspect
when 'templates'
  tree = {
    'en' => {
      'user_notifications' => {
        'welcome' => { 'subject_template' => 's', 'text_body_template' => 'b' },
        'digest' => { 'subject_template' => 's' },
        'nested' => { 'deep' => { 'subject_template' => 's', 'text_body_template' => 'b' } },
      },
      'system_messages' => { 'a' => { 'text_body_template' => 'b', 'subject_template' => 's' }, 'label' => 'text' },
    },
  }
  puts EmailTemplatesFinder.new(tree).list.inspect
  puts EmailTemplatesFinder.new({}).list.inspect
  puts EmailTemplatesFinder.new({ 'en' => { 'x' => 3 } }).list.inspect
when 'editable'
  fields = Reviewable::EditableFields.new
  fields.add('title', :text)
  fields.add('category_id', :category)
  puts fields.map(&:id).inspect, fields.map(&:type).inspect, fields.map(&:server_action).inspect
  puts fields.first.class.name, fields.count, Reviewable::EditableFields::Field.superclass.name
when 'sidekiq'
  reporter = SidekiqLogsterReporter.new
  logger = Logster.logger
  begin
    raise ArgumentError, ' broken '
  rescue => e
    reporter.call(e, { job: 'Jobs::X', queue: 'low' })
  end
  puts logger.lines.size, logger.lines.last[0..4].inspect, logger.lines.last[5].inspect, logger.lines.last[6].inspect
  puts Thread.current[Logster::Logger::LOGSTER_ENV].inspect
  puts reporter.call(Jobs::HandledExceptionWrapper.new('x')).inspect, logger.lines.size
  no_backtrace = RuntimeError.new('plain')
  reporter.call(no_backtrace)
  puts logger.lines.size, logger.lines.last[6].inspect, logger.lines.last[5].inspect
end
