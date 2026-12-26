#pragma once

#include "RoutingModel.h"

namespace xtc
{
int nextLinkGroupColourId (const std::vector<LinkGroup>& groups);
int findLinkGroupIndex (const std::vector<LinkGroup>& groups, ChannelLayer layer, int channelIndex);
bool isLinkGroupHost (const std::vector<LinkGroup>& groups, int groupIndex, int channelIndex);
bool isLinkGroupSlave (const std::vector<LinkGroup>& groups, int groupIndex, int channelIndex);
void createLinkGroup (std::vector<LinkGroup>& groups, ChannelLayer layer, int hostChannel);
void removeLinkGroup (std::vector<LinkGroup>& groups, int groupIndex);
void addChannelToLinkGroup (std::vector<LinkGroup>& groups, int groupIndex, int channelIndex);
void removeChannelFromLinkGroup (std::vector<LinkGroup>& groups, int groupIndex, int channelIndex);
// Copies the host's correction to its members. A member keeps its own role,
// position and signal source: a linked SUB still plays the SUB feed.
void copyLinkedChannelSettings (RoutingState&, ChannelLayer layer, int hostChannel);
} // namespace xtc
