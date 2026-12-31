# frozen_string_literal: true
CASES.concat([cmd("48x32", "yuv420p", "setrange=full,negate"), cmd("48x32", "yuv420p", "setparams=colorspace=bt709,colormatrix=dst=bt601"),
              cmd("48x32", "gbrp", "setsar=2,setdar=4/3,hflip"), cmd("48x32", "gray", "setrange=full")])
