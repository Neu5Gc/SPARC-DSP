#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace xtc::spatial
{
// Control worker only. Angles in degrees (+X front, +Y left, +Z up).
class Fine32PackedBank final
{
public:
    static constexpr int taps=384, rows=241, extra=31000;
    struct Response
    {
        float h[2][taps]{}; // causal order, aligned, delay removed
        float delay[2]{};   // 48 kHz samples including lookahead, [18,105)
    };
    using Query=std::function<bool(double az,double el,Response&)>;
    // Supply the offline minimum-phase field. Returning false cancels the build.
    static std::shared_ptr<const Fine32PackedBank> create(const Query&);
    std::size_t directions() const noexcept {return cells.size();}
    std::size_t bytes() const noexcept;
private:
    Fine32PackedBank()=default;
    friend class Fine32DynamicRenderer;
    struct Cell {std::uint16_t h[2][taps];float delay[2];};
    struct Stencil {std::uint16_t id[4];float weight[4];};
    std::vector<Cell> cells;
    std::vector<Stencil> map;
    std::array<int,rows+1> offset{};
};

// One instance per mono source. All four operations are audio-thread only.
// Keep the immutable bank alive through the last process call.
class Fine32DynamicRenderer final
{
public:
    static constexpr int blockSize=128, step=32;
    struct Pose {double az=0,el=0;};
    using Config=std::array<Pose,5>; // samples 0,32,64,96,128; share endpoints
    enum class Tracking { continuous, sparseSensor };
    bool prepare(const Fine32PackedBank&,int sampleRate,int block,
                 Tracking=Tracking::continuous) noexcept;
    bool setConfig(const Config&) noexcept; // invalid pose leaves previous config intact
    void reset() noexcept;
    // 128 mono samples in, 256 interleaved L/R samples out.
    void process(const float* mono,float* stereo) noexcept;
private:
    using Response=Fine32PackedBank::Response;
    void fetch(Response&,Pose,Pose) noexcept;
    void lookup(Response&,Pose,int ear) const noexcept;
    float delayed(int ear,float delay) const noexcept;
    const Fine32PackedBank* bank=nullptr;
    Tracking tracking{};
    Config config{};
    bool primed=false;
    Pose filtered{},velocity{};
    float input[Fine32PackedBank::taps+blockSize]{},history[2][256]{};
    Response edge[2]{}; // reversed taps for forward contiguous reads
    unsigned pos=0;
};
}
