#pragma once
#include "store.hpp"
struct DevEnv {
  Json json;
  StrMap outputs, oldOutputs;
  Str path, bash;
};
DevEnv devEnv(const Str &drvPath);
Str devScript(const DevEnv &e, bool redirectOutputs);
