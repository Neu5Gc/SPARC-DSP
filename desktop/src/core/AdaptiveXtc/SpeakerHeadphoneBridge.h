#pragma once
namespace xtc::adaptive
{
class SpeakerHeadphoneBridge final
{
  public:
    // Time-aligned ear renders at 48 kHz. Three minimum-phase shelves per ear,
    // each [b0,b1,a1] with denominator 1+a1*z^-1.
    using Coefficients = double[18];
    bool prepare(int rate, const Coefficients &coefficients) noexcept;
    void reset() noexcept;
    void setConfig(bool headphones) noexcept
    {
        hp = headphones;
    }
    // Input speaker L/R then headphone L/R. Output stereo.
    void process(const float (*x)[4], float (*out)[2], int n) noexcept;

  private:
    struct K
    {
        double a{}, b{}, c{}, d{};
        double energy(double x) noexcept
        {
            double y = 1.53512485958697 * x + a;
            a = -2.69169618940638 * x + 1.69065929318241 * y + b;
            b = 1.19839281085285 * x - .73248077421585 * y;
            double z = y + c;
            c = -2 * y + 1.99004745483398 * z + d;
            d = y - .99007225036621 * z;
            return z * z;
        }
    };
    double eq[2][3][3]{}, state[2][3]{}, fade[385]{};
    K k[2][2]{};
    double ring[2][19200]{}, sum[2]{}, target = 1, gain = 1;
    int pos = 0, phase = 0;
    bool ready = false, hp = false;
};
} // namespace xtc::adaptive
