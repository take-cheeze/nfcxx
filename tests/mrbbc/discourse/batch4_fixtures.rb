# Fixtures for tests/bc2cpp/mrbbc_discourse_batch4.rb: what the pinned SeedData::AdminDashboardSections and ThemeStore::DirectoryImporter
# call outside themselves: an in-memory AdminDashboardSection table, its configuration, the theme
# importer base class (a temp folder) and a FileUtils with mkdir_p and cp_r.
module AdminDashboardSectionConfiguration
  KNOWN_SECTIONS = %w[overview traffic health].freeze
end

class AdminDashboardSection
  ROWS = []
  Row = Struct.new(:section_id, :position, :visible)

  def self.exists?(section_id:) = ROWS.any? { |row| row.section_id == section_id }

  def self.maximum(_column)
    ROWS.empty? ? nil : ROWS.map(&:position).max
  end

  def self.create!(section_id:, position:, visible:) = ROWS << Row.new(section_id, position, visible)
end

module ThemeStore
  class BaseImporter
    def temp_folder = $temp_folder
  end
end

# FileUtils.mkdir_p and cp_r (a file, or a directory's files one level down), the same for both sides
module FileUtils
  def self.mkdir_p(path)
    return if Dir.exist?(path)
    mkdir_p(File.dirname(path)) unless File.dirname(path) == path
    Dir.mkdir(path)
  end

  def self.cp_r(source, destination)
    if File.directory?(source)
      target = File.join(destination, File.basename(source))
      mkdir_p(target)
      Dir.glob('*', base: source).sort.each { |name| File.write(File.join(target, name), File.read(File.join(source, name))) }
    else
      File.write(File.join(destination, File.basename(source)), File.read(source))
    end
  end
end
