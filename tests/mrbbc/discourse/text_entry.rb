# The calls of mrbbc_discourse_text.rb, the same program for CRuby (after the pinned text_cleaner.rb is required) and for
# the native build (after the same file's source). SiteSetting is the explicit configuration boundary: ARGV[1] holds
# title_prettify, allow_uppercase_posts and title_remove_extraneous_space as "0"/"1" flags and ARGV[2] the default locale.
# The result is written by a typed, length-prefixed serializer (no interpreter's inspect format is compared).
class SiteSetting
  def self.title_prettify
    $text_flags[0] == "1"
  end

  def self.allow_uppercase_posts
    $text_flags[1] == "1"
  end

  def self.title_remove_extraneous_space
    $text_flags[2] == "1"
  end

  def self.default_locale
    $text_locale
  end
end

def text_ser(v)
  case v
  when nil then "n"
  when true then "t"
  when false then "f"
  when Symbol then "y" + v.to_s
  when String then "s" + v.bytesize.to_s + ":" + v
  when Hash then "h" + v.size.to_s + "{" + v.map { |k, x| text_ser(k) + "=>" + text_ser(x) }.join(",") + "}"
  else "?" + v.class.to_s
  end
end

# clean's options from letters: each letter turns one on; "t" sets case_option: :turkic
def text_opts(letters)
  names = { "!" => :deduplicate_exclamation_marks, "?" => :deduplicate_question_marks, "U" => :replace_all_upper_case,
            "C" => :capitalize_first_letter, "P" => :remove_all_periods_from_the_end, "S" => :remove_extraneous_space,
            "I" => :fixes_interior_spaces, "W" => :strip_whitespaces, "Z" => :strip_zero_width_spaces }
  opts = {}
  letters.each_char do |ch|
    if ch == "t"
      opts[:case_option] = :turkic
    elsif names.key?(ch)
      opts[names[ch]] = true
    end
  end
  opts
end

$text_flags = ARGV[1]
$text_locale = ARGV[2]
mode = ARGV[0]
input = ARGV[3]
out =
  if mode == "title"
    before = input.dup
    result = TextCleaner.clean_title(input)
    # clean copies its argument: the caller's String is unchanged
    text_ser(result) + (input == before ? "" : "|changed")
  elsif mode == "clean"
    text_ser(TextCleaner.clean(input, text_opts(ARGV[4])))
  elsif mode == "options"
    text_ser(TextCleaner.title_options)
  elsif mode == "normalize"
    text_ser(TextCleaner.normalize_whitespaces(input == "~" ? nil : input))
  else
    "unknown mode"
  end
$stdout.write(out)
0
