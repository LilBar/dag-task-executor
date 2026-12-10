#include "dag/output_store.hpp"

#include <stdexcept>
#include <utility>

namespace dag {

OutputStore::OutputStore(std::size_t node_count) : outputs_(node_count) {}

// Caller holds the executor mutex.
// Single publication: a slot may be filled only once.
void OutputStore::put_locked(NodeId node, const OutputHandle& output) {
    OutputHandle& slot = outputs_.at(node);
    if (slot) {
        throw std::logic_error("OutputStore: output already published");
    }
    slot = output;  // copy: the caller keeps its own handle until unlock
}

// Returns a copy, so the store keeps its own handle.
OutputHandle OutputStore::get_locked(NodeId node) const {
    return outputs_.at(node);
}

// Moves the handle out. The slot becomes empty, so the store no longer owns it.
// A moved-from shared_ptr is guaranteed empty. The caller must keep the returned
// handle alive until after unlock.
OutputHandle OutputStore::take_locked(NodeId node) {
    return std::move(outputs_.at(node));
}

}  // namespace dag