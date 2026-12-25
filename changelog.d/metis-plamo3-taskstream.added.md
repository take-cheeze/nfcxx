- `tools/metis-llm/plamo3/taskstream/fused_build.rb`: builds the fused PLaMo 3 model for the Metis without Python or the SDK's
  alto compiler. Ruby writes the AI cores' task streams, constants and container; only the SDK's native C compiler is still used.
  Five of the seven kernels are word for word alto's, the others give the same bits. CI checks them without the SDK.
