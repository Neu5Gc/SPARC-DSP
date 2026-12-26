#pragma once
#include "../src/core/Spatialization/NextGenStereoPipeline.h"
#include <cmath>

struct VirtualRoomFixture
{
    using Bank = xtc::spatial::VirtualRoomBank;
    Bank bank;
    Bank::Cell cells[8]{};
    Bank::Stencil map[8]{};
    Bank::DistanceTable distance{};
    float up[65]{};
    bool setup()
    {
        int sizes[]{4, 4};
        up[32] = 1;
        up[31] = up[33] = .5f;
        for (int i = 0; i < 8; ++i)
        {
            map[i].id[0] = std::uint16_t(i);
            map[i].weight[0] = 1;
            for (int e = 0; e < 2; ++e)
            {
                cells[i].h[e][383] = 0x3800;
                cells[i].delay[e] = float(48 + (e ? -1 : 1) * 4 * std::sin(i * 1.57079632679));
            }
        }
        for (auto &plane : distance)
            for (auto &row : plane)
                row[0] = 1;
        return bank.initialise(sizes, 2, cells, 8, map, 8, up, distance);
    }
};
