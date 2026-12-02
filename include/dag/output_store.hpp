#pragma once
#include <vector>

#include "dag/types.hpp"

namespace dag {

class OutputStore {
public:
    explicit OutputStore(std::size_t node_count);

    // Require the executor mutex when the owning run is shared.
    // Publish once into an empty slot. The caller retains an owner through unlock.
    void put_locked(NodeId node, const OutputHandle& output);
    OutputHandle get_locked(NodeId node) const;
    // Move ownership out of the slot. Keep the returned handle alive through unlock.
    [[nodiscard]] OutputHandle take_locked(NodeId node);

private:
    std::vector<OutputHandle> outputs_;
};

}  // namespace dag
