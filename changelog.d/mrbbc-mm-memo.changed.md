mrbbc runtime: whether a class's chain has a `method_missing` is kept by class for one method epoch (MM_MEMO). A program
with a `method_missing` anywhere asked it at every call of a builtin's name on a program object (`obj.respond_to?(:x)`,
`obj.is_a?(M)`), and the lookup was a quarter of such a call in the pinned Discourse world.
