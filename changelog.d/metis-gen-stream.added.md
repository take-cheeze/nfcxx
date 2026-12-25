- `scripts/uopgen/metis_gen.rb --axm=FILE`: compiles int8 CNNs for the Metis straight to the AI core's task stream, without Python or
  the SDK's alto compiler (only its native C compiler). ResNet-18/50 and MobileNetV2/V3 are bit-exact on the card and take 24 to
  34% less time an image than alto's programs. CI runs the streams in an interpreter. Every operation of the
  lowering has a stream, bilinear resizes by any ratio and attention included.
