#include "LinkGroupOperations.h"

#include <algorithm>

namespace xtc
{
int nextLinkGroupColourId (const std::vector<LinkGroup>& groups)
{
    int maximum = -1;
    for (const auto& group : groups)
        maximum = juce::jmax (maximum, group.colourId);
    return maximum + 1;
}

int findLinkGroupIndex (const std::vector<LinkGroup>& groups, ChannelLayer layer, int channelIndex)
{
    for (size_t index = 0; index < groups.size(); ++index)
    {
        const auto& group = groups[index];
        if (group.layer != layer)
            continue;
        if (std::find (group.memberChannels.begin(), group.memberChannels.end(), channelIndex) != group.memberChannels.end())
            return (int) index;
    }

    return -1;
}

bool isLinkGroupHost (const std::vector<LinkGroup>& groups, int groupIndex, int channelIndex)
{
    return groupIndex >= 0
        && juce::isPositiveAndBelow (groupIndex, (int) groups.size())
        && groups[(size_t) groupIndex].hostChannel == channelIndex;
}

bool isLinkGroupSlave (const std::vector<LinkGroup>& groups, int groupIndex, int channelIndex)
{
    return groupIndex >= 0
        && juce::isPositiveAndBelow (groupIndex, (int) groups.size())
        && groups[(size_t) groupIndex].hostChannel != channelIndex;
}

void createLinkGroup (std::vector<LinkGroup>& groups, ChannelLayer layer, int hostChannel)
{
    LinkGroup group;
    group.layer = layer;
    group.hostChannel = hostChannel;
    group.memberChannels.push_back (hostChannel);
    group.colourId = nextLinkGroupColourId (groups);
    groups.push_back (std::move (group));
}

void removeLinkGroup (std::vector<LinkGroup>& groups, int groupIndex)
{
    if (juce::isPositiveAndBelow (groupIndex, (int) groups.size()))
        groups.erase (groups.begin() + groupIndex);
}

void removeChannelFromLinkGroup (std::vector<LinkGroup>& groups, int groupIndex, int channelIndex)
{
    if (! juce::isPositiveAndBelow (groupIndex, (int) groups.size()))
        return;

    auto& group = groups[(size_t) groupIndex];
    group.memberChannels.erase (std::remove (group.memberChannels.begin(), group.memberChannels.end(), channelIndex),
                                group.memberChannels.end());
    if (group.memberChannels.size() <= 1)
        removeLinkGroup (groups, groupIndex);
}

void addChannelToLinkGroup (std::vector<LinkGroup>& groups, int groupIndex, int channelIndex)
{
    if (! juce::isPositiveAndBelow (groupIndex, (int) groups.size()))
        return;

    const auto existing = findLinkGroupIndex (groups, groups[(size_t) groupIndex].layer, channelIndex);
    if (existing >= 0 && existing != groupIndex)
        removeChannelFromLinkGroup (groups, existing, channelIndex);

    if (! juce::isPositiveAndBelow (groupIndex, (int) groups.size()))
        return;

    auto& group = groups[(size_t) groupIndex];
    if (std::find (group.memberChannels.begin(), group.memberChannels.end(), channelIndex) == group.memberChannels.end())
        group.memberChannels.push_back (channelIndex);
}
} // namespace xtc
