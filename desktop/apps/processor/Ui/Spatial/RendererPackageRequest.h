// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "Spatialization/SpatialConfiguration.h"
#include <utility>

namespace xtc::spatial
{
// Message thread only. The renderer page and the session are joined by one callback that
// carries a configuration. A complete package must stay apart from the draft until it is
// installed, and its settings alone cannot tell it from an ordinary edit.
class RendererPackageRequest
{
public:
    explicit RendererPackageRequest(const SpatialConfiguration& candidate):outer(std::exchange(active,&candidate)){}
    ~RendererPackageRequest(){active=outer;}
    RendererPackageRequest(const RendererPackageRequest&)=delete;
    RendererPackageRequest& operator=(const RendererPackageRequest&)=delete;
    static bool covers(const SpatialConfiguration& candidate) noexcept {return active==&candidate;}
private:
    inline static const SpatialConfiguration* active=nullptr;
    const SpatialConfiguration* outer;
};
}
