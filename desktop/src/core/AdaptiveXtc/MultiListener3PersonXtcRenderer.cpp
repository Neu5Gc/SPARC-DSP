#include "MultiListener3PersonXtcRenderer.h"
#include "PlanarXtcFir.h"
namespace xtc::adaptive
{

bool MultiListener3PersonXtcRenderer::prepare(const float *fir, int channels) noexcept
{
    if (!setConfig(fir, channels))
        return false;
    reset();
    return true;
}
void MultiListener3PersonXtcRenderer::reset() noexcept
{
    std::memset(history, 0, sizeof history);
}
bool MultiListener3PersonXtcRenderer::setConfig(const float *fir, int channels) noexcept
{
    if (channels != 7 && channels != 9)
        return false;
    return detail::setConfig(fir, channels, weights, outputs);
}
bool MultiListener3PersonXtcRenderer::process(const float *l, const float *r, float *const *out, int frames) noexcept
{
    return detail::process(l, r, out, frames, history, weights, outputs);
}
} // namespace xtc::adaptive
