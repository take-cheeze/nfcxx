- Native code of image models (`scripts/uopgen/vision/host.rb`) could give wrong rows where images next to each other in the result were made
  from different rows of the same image, or where one step reads an image both directly and through another step. Tables that are read at
  what another table has did not compile.
