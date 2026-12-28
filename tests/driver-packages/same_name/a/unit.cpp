// Two files of one name that define no external name, with a template instantiated for a type of each (protobuf's
// compiler/{cpp,java,php}/generator_unittest.cc). Neither the start-up routines nor the instances may be taken for one another.
#include "../unit.h"
namespace {
struct Local { static int value() { return 1; } };
struct Init { Init() { seen += Tag<Local>().get(); } } init;
}
