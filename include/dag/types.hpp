#pragma once
#include <any>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace dag {

using NodeId = std::size_t;
using RunId = std::uint64_t;
using Output = std::any;
using OutputHandle = std::shared_ptr<const Output>;
using Inputs = std::vector<OutputHandle>;
using TaskFunction = std::function<Output(const Inputs&)>;

enum class NodeState { Pending, Ready, Running, Succeeded, Failed, Skipped, Cancelled };
enum class RunState { Active, Cancelling, Finalizing, Finished };

struct WorkItem {
    RunId run;
    NodeId node;
};

}  // namespace dag
