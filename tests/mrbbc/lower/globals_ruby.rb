# Standard Ruby globals: $VERBOSE, $DEBUG, $$, $LOAD_PATH / $:, $LOADED_FEATURES / $"
v0 = $VERBOSE
d0 = $DEBUG
$VERBOSE = true
$DEBUG = true
$LOAD_PATH << "custom_lib"
$LOADED_FEATURES << "custom_feat.rb"

r = [
  v0,
  d0,
  $VERBOSE,
  $DEBUG,
  $$.is_a?(Integer),
  $LOAD_PATH.include?("custom_lib"),
  $:.include?("custom_lib"),
  $LOADED_FEATURES.include?("custom_feat.rb"),
  $".include?("custom_feat.rb"),
]
r
