#pragma once

#include "render_graph.hpp"
#include "renderer_post_subgraph_plan.hpp"

#include <functional>
#include <utility>

namespace hs
{
using PostPassCallback = std::move_only_function<void(RenderPassContext &)>;
using PostPassCallbacks = std::array<PostPassCallback, 9>;

[[nodiscard]] Result BuildPostSubgraphs(RenderGraphBuilder &graph,
    const PostSubgraphInputs &inputs, const PostSubgraphTargets &targets,
    PostPassCallbacks callbacks, PostSubgraphOutputs &outputs);
}
