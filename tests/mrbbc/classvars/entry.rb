# Shared entry: ARGV[0] names the probe. An uncaught NameError ends the program with status 1.
name = ARGV[0]
out = nil
out = (CvFixture.bump; CvFixture.bump; CvFixture.count.to_s) if name == "bump"
out = CvFixture.count_defined if name == "count_defined"
out = CvFixture.lazy_defined if name == "lazy_defined_before"
out = CvFixture.lazy if name == "lazy"
out = CvFixture.lazy_defined if name == "lazy_defined_after"
out = CvFixture.missing if name == "missing"
$stdout.write(out.nil? ? "<nil>" : out)
0
