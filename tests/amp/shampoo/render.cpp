// Renders one of shampoo's shaders into a texture and writes it as a PPM. run.sh puts `#include "<shader>"` in SHADER_HPP.
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "will_shim.hpp"

namespace amp_shader {
using namespace will::amp;
using namespace will::amp::shader;

struct inputs {
  texture_view<unorm_4, 2> texture;
  float_2 resolution;
  float time;
};

// the interface shampoo's src/main.cpp gives its shaders
template <typename T> struct amp_shader_base {
  static void apply_shader(const inputs &input, accelerator_view &accv) {
    const T shader(input);
    auto texture = input.texture;
    const auto resolution = input.resolution;
    parallel_for_each(accv, texture.extent, [=](index<2> idx) restrict(amp) {
      texture.set(idx, shader(get_coord(idx, resolution)));
    });
  }
};
}  // namespace amp_shader

#include SHADER_HPP

int main(int argc, char **argv) {
  using namespace will::amp;
  namespace config = amp_shader::config;
  const int w = argc > 2 ? std::atoi(argv[2]) : config::width;
  const int h = argc > 3 ? std::atoi(argv[3]) : config::height;
  const float time = argc > 4 ? (float)std::atof(argv[4]) : 1.0f;
  texture<unorm_4, 2> tex(h, w, 8u);
  texture_view<unorm_4, 2> view(tex);
  accelerator_view accv = accelerator().get_default_view();
  config::shader::apply_shader({view, float_2((float)w, (float)h), time}, accv);
  std::vector<unsigned char> rgba((size_t)w * h * 4);
  concurrency::graphics::copy(tex, rgba.data(), (unsigned)rgba.size());
  std::FILE *f = std::fopen(argc > 1 ? argv[1] : "out.ppm", "wb");
  if (!f) return 1;
  std::fprintf(f, "P6\n%d %d\n255\n", w, h);
  for (size_t k = 0; k < (size_t)w * h; k++) std::fwrite(&rgba[k * 4], 1, 3, f);
  return std::fclose(f) != 0;
}
