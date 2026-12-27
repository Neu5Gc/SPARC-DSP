#include "HeadphoneHpTfProcessor.h"
#include <algorithm>
#include <cmath>
namespace xtc::spatial
{

double HeadphoneHpTfProcessor::Path::tick(double x, int ch) noexcept
{
    for (int i = 0; i < 9; ++i)
    {
        const auto &c = profile.sos[i];
        auto &s = state[i];
        double y = x * c[0][ch] + s[0][ch];
        s[0][ch] = x * c[1][ch] - y * c[3][ch] + s[1][ch];
        s[1][ch] = x * c[2][ch] - y * c[4][ch];
        x = y;
    }
    history[cursor][ch] = history[cursor + 80][ch] = x;
    double y = 0;
    for (int j = 0; j < 80; ++j)
        y += history[cursor + j][ch] * profile.taps[j][ch];
    return y;
}
void HeadphoneHpTfProcessor::prepare(const Profile &p) noexcept
{
    paths[0] = Path{p};
    active = 0;
    fade = fadeFrames;
}
void HeadphoneHpTfProcessor::reset() noexcept
{
    prepare(paths[fade < fadeFrames ? 1 - active : active].profile);
}
bool HeadphoneHpTfProcessor::setConfig(const Profile &p) noexcept
{
    if (fade < fadeFrames)
        return false;
    paths[1 - active] = Path{p};
    fade = 0;
    return true;
}
void HeadphoneHpTfProcessor::process(const double *in, double *out, int frames) noexcept
{
    if (!in || !out) return;
    for (int i = 0; i < frames; ++i)
    {
        auto &a = paths[active];
        auto &b = paths[1 - active];
        a.cursor = a.cursor ? a.cursor - 1 : 79;
        if (fade < fadeFrames)
            b.cursor = b.cursor ? b.cursor - 1 : 79;
        for (int c = 0; c < 2; ++c)
        {
            const double raw = in[2 * i + c];
            const double x = std::isfinite(raw) ? raw : 0.0;
            double y = a.tick(x, c);
            if (fade < fadeFrames)
            {
                double t = double(fade) / (fadeFrames - 1);
                y += (b.tick(x, c) - y) * t * t * (3 - 2 * t);
            }
            out[2 * i + c] = y;
        }
        if (fade < fadeFrames && ++fade == fadeFrames)
            active = 1 - active;
    }
}
} // namespace xtc::spatial
