#pragma once
#include <exception>
#include <vector>

#include "dag/types.hpp"

namespace dag {

struct NodeResult {
    NodeState state = NodeState::Pending;
    std::exception_ptr error;
    OutputHandle output;
};

// Entries are indexed by NodeId. A null output means it was not retained.
struct Result {
    RunId run;
    std::vector<NodeResult> nodes;
};

}  // namespace dag
