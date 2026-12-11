# The json gem's lib/json/common.rb is not loaded: the test's app.rb defines the constants and exceptions the extension reads.
# The file is empty so that the extension's rb_require("json/common") finds it under CRuby (the layer's require is a no-op).
