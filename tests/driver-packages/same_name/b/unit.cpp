#include "../unit.h"
namespace {
struct Local { static int value() { return 20; } };
struct Init { Init() { seen += Tag<Local>().get(); } } init;
}
