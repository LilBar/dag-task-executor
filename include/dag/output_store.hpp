#pragma once
#include <vector>

#include "dag/types.hpp"

namespace dag {

class OutputStore {
public:
    explicit OutputStore(std::size_t node_count);

    // Require the executor mutex when the owning run is shared.
    void put_locked(NodeId node, OutputHandle output);
    OutputHandle get_locked(NodeId node) const;
    // Release the returned handle outside the mutex.
    OutputHandle take_locked(NodeId node);

private:
    std::vector<OutputHandle> outputs_;
};

}  // namespace dag
