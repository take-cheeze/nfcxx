# The twelve key_* readers the anonymous cache key calls on its helper (the request-dependent state). Values come from the
# entry; each reader returns the value at its segment position in the key order, so the key is exercised per segment.
class ProductionKeyHelper
  def initialize(values)
    @values = values
  end
  def key_is_mobile?
    @values[0]
  end
  def key_is_crawler?
    @values[1]
  end
  def key_is_old_browser?
    @values[2]
  end
  def key_is_modern_mobile_device?
    @values[3]
  end
  def key_has_brotli?
    @values[4]
  end
  def key_cache_theme_ids
    @values[5]
  end
  def key_compress_anon
    @values[6]
  end
  def key_locale
    @values[7]
  end
  def key_automatically_translate
    @values[8]
  end
  def key_forced_color_mode
    @values[9]
  end
  def key_color_scheme_id
    @values[10]
  end
  def key_dark_scheme_id
    @values[11]
  end
end
