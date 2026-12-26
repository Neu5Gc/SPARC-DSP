#include "AsymmetricRoomXtcRenderer.h"
#include "PlanarXtcFir.h"
namespace xtc::adaptive
{

bool AsymmetricRoomXtcRenderer::prepare(const float *fir) noexcept
{
    if (!setConfig(fir))
        return false;
    reset();
    return true;
}
void AsymmetricRoomXtcRenderer::reset() noexcept
{
    std::memset(history, 0, sizeof history);
}
bool AsymmetricRoomXtcRenderer::setConfig(const float *fir) noexcept
{
    return detail::setConfig(fir, 2, weights, outputs);
}
bool AsymmetricRoomXtcRenderer::process(const float *l, const float *r, float *lo, float *ro, int frames) noexcept
{
    float *out[] = {lo, ro};
    return detail::process(l, r, out, frames, history, weights, outputs);
}
} // namespace xtc::adaptive
