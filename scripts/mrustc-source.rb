# Prepare the pinned mrustc source checkout without publishing a fork or vendoring its diff.
require "open3"
require "tmpdir"

src, url, tree = ARGV
fork = "6c360afd9c45c8fdec0f14b559def94dddff8352"
# The next two fork commits preserve inline hints and emit field type records.
inline = "faadb37e2f71b07ec132090ff5f0b9b55b2cc6e8"
base = "d85e86b199e2522d74bee19efa6ebf3af596270f"
upstream = "a183c7b4726bbc1af1a853172ee52cf107b6af63"

# Use a temporary index so a failed replay leaves the checkout untouched.
def git_output(*args, env: {}, input: "")
  out, status = Open3.capture2(env, "git", *args, stdin_data: input)
  exit(status.exitstatus || 1) unless status.success?
  out
end

Dir.chdir(src) do
  abort "setup-mrustc: local changes in #{src}, please save them first" unless system("git", "diff", "--quiet", "HEAD")
  unless system("git", "cat-file", "-e", fork)
    git_output("fetch", url, fork)
  end
  unless system("git", "cat-file", "-e", upstream)
    git_output("fetch", "https://github.com/thepowersgang/mrustc", upstream)
  end
  unless git_output("rev-parse", "HEAD^{tree}").strip == tree
    git_output("fetch", url, inline) unless system("git", "cat-file", "-e", inline)
    patch = git_output("diff", "--no-renames", "-U1", base, fork)
    # Upstream moved the unique_ptr from the module entry to the individual HIR item.
    patch.sub!("vi.second->publicity.is_global()", "vi.second.publicity.is_global()")
    patch.sub!("return e->m_params;", "return (*e)->m_params;")
    Dir.mktmpdir do |dir|
      index = { "GIT_INDEX_FILE" => "#{dir}/index" }
      git_output("read-tree", upstream, env: index)
      git_output("apply", "--cached", "-", env: index, input: patch)
      extra = git_output("diff", "--no-renames", "#{inline}~2", inline)
      git_output("apply", "--cached", "-", env: index, input: extra)
      git_output("apply", "--cached", File.join(__dir__, "mrustc-inline.patch"), env: index)
      git_output("apply", "--cached", File.join(__dir__, "mrustc-reader.patch"), env: index)
      # Incremental interned-string order and one walk for a library's link functions.
      git_output("apply", "--cached", File.join(__dir__, "mrustc-frontend.patch"), env: index)
      # The callee-first inliner and its cache of library instances (docs/notes/mrustc-speed.md).
      git_output("apply", "--cached", File.join(__dir__, "mrustc-instances.patch"), env: index)
      # The borrow checker's facts in the monomir dump (MRUSTC_MMIR_BORROW_FACTS, docs/notes/mrustc-borrowck.md).
      git_output("apply", "--cached", File.join(__dir__, "mrustc-borrow-facts.patch"), env: index)
      # Trait lookups that were made twice or for nothing, and symbols written to strings (docs/notes/mrustc-speed.md).
      git_output("apply", "--cached", File.join(__dir__, "mrustc-lookups.patch"), env: index)
      # What is left of a partly moved enum is dropped, and `r = &mut *r` reads the old reference before it is replaced.
      git_output("apply", "--cached", File.join(__dir__, "mrustc-drops.patch"), env: index)
      # Checks, lookups and optimiser passes that had nothing to find (docs/notes/mrustc-speed.md).
      git_output("apply", "--cached", File.join(__dir__, "mrustc-passes.patch"), env: index)
      # Tracing, validation and type names that cost with nothing to show for it (docs/notes/mrustc-speed.md).
      git_output("apply", "--cached", File.join(__dir__, "mrustc-trace.patch"), env: index)
      actual = git_output("write-tree", env: index).strip
      abort "setup-mrustc: unexpected source tree #{actual}" unless actual == tree
    end
    commit = git_output("-c", "user.name=nfcxx", "-c", "user.email=nfcxx@localhost",
                        "commit-tree", tree, "-p", inline, "-m", "Inline small monomorphised functions and speed up the frontend")
    git_output("checkout", "--quiet", "--detach", commit.strip)
  end
end
