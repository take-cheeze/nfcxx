// World::adopt (AOT_MODULE): aot_engine.rb compiled ahead of time, and a source loaded on top of it that subclasses the
// engine's class, overrides methods the engine calls, passes the engine a block and shares a global with it.
//   aot_test MRBC LOWER METHODS BLOCKS
#include <cstdio>
#include <cstdlib>
#include <string>

#include "nfcast_rb_world.hpp"

extern "C" {
void aot_user_call(int, MV*, MV*, MV*, long);
void aot_user_yield(MV*, const MV*, MV*, long);
void aot_irep_0(MV*);
}

int main(int argc, char** argv) {
  if (argc != 5) return 2;
  nfcast_rb::PipelineCompiler compiler(argv[1], argv[2]);
  nfcast_rb::World world(&compiler);
  nfcast_rb::RunError err;
  MV ret;
  const nfcast_rb::World::Compiled engine{aot_user_call, nullptr, aot_user_yield, aot_irep_0, std::atoi(argv[3]),
                                          std::atoi(argv[4])};
  if (!world.adopt(engine, &ret, &err)) {
    std::printf("adopt: %s %s\n", err.kind.c_str(), err.message.c_str());
    return 1;
  }
  const char* game =
      "class TitleWindow < Window\n"
      "  def refresh = @drawn = \"game\"\n"
      "  def label = \"title\"\n"
      "end\n"
      "w = Window.new(3)\n"
      "t = TitleWindow.new\n"
      "t.width += 5\n"
      "$count += 1\n"
      "raise [w.describe, t.describe, t.twice { |x| x * 7 }, $count, [1, 2].map { |x| t.width + x }].inspect\n";
  const std::string want = R"(["Window:3:engine:plain", "TitleWindow:15:game:title", [7, 14], 101, [16, 17]])";
  if (world.eval(game, &ret, &err, "game.rb") || err.message != want) {
    std::printf("got %s %s\nwant %s\n", err.kind.c_str(), err.message.c_str(), want.c_str());
    return 1;
  }
  std::printf("aot test OK\n");
  return 0;
}
