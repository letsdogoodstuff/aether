#pragma once

#include <string>
#include <vector>

#include "aether/mcp/bridge.h"
#include "aether/nexus/shape.h"

namespace aether::mcp {

struct ActionRoute {
    std::string action;
    std::string command;
};
const std::vector<ActionRoute>& txn_actions();
const std::vector<ActionRoute>& sim_actions();

}  // namespace aether::mcp
