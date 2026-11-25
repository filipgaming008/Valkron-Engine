// Script.hpp declares Node& node() / const Node& node() but shipped without
// an implementation unit — any caller outside a header-inline context would
// hit an undefined reference. This file provides it (no other definitions
// belong here yet).
#include "vlk/Node/Script.hpp"

namespace vlk {

Node& Script::node() { return *node_; }

const Node& Script::node() const { return *node_; }

} // namespace vlk
