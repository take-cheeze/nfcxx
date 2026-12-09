# frozen_string_literal: true

# A stand-in for the ActiveSupport 8.1 core extensions the pinned Discourse files call (Gemfile.lock: activesupport 8.1.4.1,
# i18n 1.14.8), loaded by both the CRuby reference and the native build of the Rails-dependent Discourse tests. Each method
# follows ActiveSupport's definition; tests/bc2cpp/mrbbc_discourse_rails.rb --activesupport compares this file with the real
# gem on the test's inputs. Not covered: Unicode normalization (inputs are NFC already), tidy_bytes (inputs are valid UTF-8),
# I18n locale rules (only the default approximations), and Object#blank? for other classes.

class NilClass
  def blank? = true
  def present? = false
  def presence = nil
end

class FalseClass
  def blank? = true
  def present? = false
  def presence = nil
end

class TrueClass
  def blank? = false
  def present? = true
  def presence = self
end

class Integer
  def blank? = false
  def present? = true
  def presence = self
end

class Float
  def blank? = false
  def present? = true
  def presence = self
end

class Symbol
  def blank? = empty?
  def present? = !empty?
  def presence = empty? ? nil : self
end

class Array
  def blank? = empty?
  def present? = !empty?
  def presence = empty? ? nil : self

  def extract_options!
    if last.is_a?(Hash)
      pop
    else
      {}
    end
  end
end

class Hash
  def blank? = empty?
  def present? = !empty?
  def presence = empty? ? nil : self
end

class String
  def blank?
    empty? || /\A[[:space:]]*\z/.match?(self)
  end

  def present? = !blank?
  def presence = blank? ? nil : self

  def truncate(truncate_to, options = {})
    return dup unless length > truncate_to

    omission = options[:omission] || "..."
    length_with_room_for_omission = truncate_to - omission.length
    return omission.dup if length_with_room_for_omission <= 0

    stop =
      if options[:separator]
        rindex(options[:separator], length_with_room_for_omission) || length_with_room_for_omission
      else
        length_with_room_for_omission
      end

    +"#{self[0, stop]}#{omission}"
  end

  def parameterize(separator: "-", preserve_case: false)
    ActiveSupportFixture.parameterize(self, separator: separator, preserve_case: preserve_case)
  end
end

module ActiveSupportFixture
  # I18n::Backend::Transliterator::HashTransliterator::DEFAULT_APPROXIMATIONS (i18n, MIT license, Copyright (c) 2008 The Ruby
  # I18n team)
  DEFAULT_APPROXIMATIONS = {
    "À"=>"A", "Á"=>"A", "Â"=>"A", "Ã"=>"A", "Ä"=>"A", "Å"=>"A", "Æ"=>"AE",
    "Ç"=>"C", "È"=>"E", "É"=>"E", "Ê"=>"E", "Ë"=>"E", "Ì"=>"I", "Í"=>"I",
    "Î"=>"I", "Ï"=>"I", "Ð"=>"D", "Ñ"=>"N", "Ò"=>"O", "Ó"=>"O", "Ô"=>"O",
    "Õ"=>"O", "Ö"=>"O", "×"=>"x", "Ø"=>"O", "Ù"=>"U", "Ú"=>"U", "Û"=>"U",
    "Ü"=>"U", "Ý"=>"Y", "Þ"=>"Th", "ß"=>"ss", "ẞ"=>"SS", "à"=>"a",
    "á"=>"a", "â"=>"a", "ã"=>"a", "ä"=>"a", "å"=>"a", "æ"=>"ae", "ç"=>"c",
    "è"=>"e", "é"=>"e", "ê"=>"e", "ë"=>"e", "ì"=>"i", "í"=>"i", "î"=>"i",
    "ï"=>"i", "ð"=>"d", "ñ"=>"n", "ò"=>"o", "ó"=>"o", "ô"=>"o", "õ"=>"o",
    "ö"=>"o", "ø"=>"o", "ù"=>"u", "ú"=>"u", "û"=>"u", "ü"=>"u", "ý"=>"y",
    "þ"=>"th", "ÿ"=>"y", "Ā"=>"A", "ā"=>"a", "Ă"=>"A", "ă"=>"a", "Ą"=>"A",
    "ą"=>"a", "Ć"=>"C", "ć"=>"c", "Ĉ"=>"C", "ĉ"=>"c", "Ċ"=>"C", "ċ"=>"c",
    "Č"=>"C", "č"=>"c", "Ď"=>"D", "ď"=>"d", "Đ"=>"D", "đ"=>"d", "Ē"=>"E",
    "ē"=>"e", "Ĕ"=>"E", "ĕ"=>"e", "Ė"=>"E", "ė"=>"e", "Ę"=>"E", "ę"=>"e",
    "Ě"=>"E", "ě"=>"e", "Ĝ"=>"G", "ĝ"=>"g", "Ğ"=>"G", "ğ"=>"g", "Ġ"=>"G",
    "ġ"=>"g", "Ģ"=>"G", "ģ"=>"g", "Ĥ"=>"H", "ĥ"=>"h", "Ħ"=>"H", "ħ"=>"h",
    "Ĩ"=>"I", "ĩ"=>"i", "Ī"=>"I", "ī"=>"i", "Ĭ"=>"I", "ĭ"=>"i", "Į"=>"I",
    "į"=>"i", "İ"=>"I", "ı"=>"i", "Ĳ"=>"IJ", "ĳ"=>"ij", "Ĵ"=>"J", "ĵ"=>"j",
    "Ķ"=>"K", "ķ"=>"k", "ĸ"=>"k", "Ĺ"=>"L", "ĺ"=>"l", "Ļ"=>"L", "ļ"=>"l",
    "Ľ"=>"L", "ľ"=>"l", "Ŀ"=>"L", "ŀ"=>"l", "Ł"=>"L", "ł"=>"l", "Ń"=>"N",
    "ń"=>"n", "Ņ"=>"N", "ņ"=>"n", "Ň"=>"N", "ň"=>"n", "ŉ"=>"'n", "Ŋ"=>"NG",
    "ŋ"=>"ng", "Ō"=>"O", "ō"=>"o", "Ŏ"=>"O", "ŏ"=>"o", "Ő"=>"O", "ő"=>"o",
    "Œ"=>"OE", "œ"=>"oe", "Ŕ"=>"R", "ŕ"=>"r", "Ŗ"=>"R", "ŗ"=>"r", "Ř"=>"R",
    "ř"=>"r", "Ś"=>"S", "ś"=>"s", "Ŝ"=>"S", "ŝ"=>"s", "Ş"=>"S", "ş"=>"s",
    "Š"=>"S", "š"=>"s", "Ţ"=>"T", "ţ"=>"t", "Ť"=>"T", "ť"=>"t", "Ŧ"=>"T",
    "ŧ"=>"t", "Ũ"=>"U", "ũ"=>"u", "Ū"=>"U", "ū"=>"u", "Ŭ"=>"U", "ŭ"=>"u",
    "Ů"=>"U", "ů"=>"u", "Ű"=>"U", "ű"=>"u", "Ų"=>"U", "ų"=>"u", "Ŵ"=>"W",
    "ŵ"=>"w", "Ŷ"=>"Y", "ŷ"=>"y", "Ÿ"=>"Y", "Ź"=>"Z", "ź"=>"z", "Ż"=>"Z",
    "ż"=>"z", "Ž"=>"Z", "ž"=>"z", "Ǫ"=>"O", "ǫ"=>"o", "Ǭ"=>"O",
    "ǭ"=>"o"
  }.freeze

  # ActiveSupport::Inflector.transliterate with I18n's default approximations: each non-ASCII character becomes its
  # approximation, else "?"
  def self.transliterate(string)
    return string.dup if string.ascii_only?

    string.gsub(/[^\x00-\x7f]/) { |char| DEFAULT_APPROXIMATIONS[char] || "?" }
  end

  # ActiveSupport::Inflector.parameterize
  def self.parameterize(string, separator: "-", preserve_case: false)
    separator ||= ""
    parameterized_string = transliterate(string).gsub(/[^a-z0-9\-_]+/i, separator)
    unless separator.empty?
      if separator.length == 1
        parameterized_string = parameterized_string.squeeze(separator)
      else
        raise NotImplementedError, "a separator longer than one character is not in the fixture"
      end
      parameterized_string = parameterized_string.delete_prefix(separator).delete_suffix(separator)
    end
    parameterized_string = parameterized_string.downcase unless preserve_case
    parameterized_string
  end
end
