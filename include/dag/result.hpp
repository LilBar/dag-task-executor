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

// One entry per NodeId preserves terminal status and any recorded error.
// Pending professor approval: retain successful sink outputs and release intermediate
// outputs after their last consumer finishes. A null handle denotes no retained value.
struct Result {
    RunId run;
    std::vector<NodeResult> nodes;
};

}  // namespace dag
