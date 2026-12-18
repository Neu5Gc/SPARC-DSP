#pragma once
#include <array>
#include <memory>
#include <vector>

namespace xtc {struct MonoCorrectionProfile;}
namespace xtc::spatial
{
// Linear speaker-from-ear paths. The optional nonlinear input stage is separate.
struct RmsFirBank
{
    std::array<std::vector<float>,4> taps;
    float trim=1;
    std::shared_ptr<const MonoCorrectionProfile> monoProfile;
};
}
