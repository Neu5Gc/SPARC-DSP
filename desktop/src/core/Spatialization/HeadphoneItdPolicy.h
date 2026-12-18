#pragma once
namespace xtc::spatial {
// Missing persisted field uses the previous measured-mean behaviour.
enum class HeadphoneItdPolicy { measuredMean = 0, modelAssistedMean = 1 };
inline bool validHeadphoneItdPolicy(HeadphoneItdPolicy p)
{ return p==HeadphoneItdPolicy::measuredMean || p==HeadphoneItdPolicy::modelAssistedMean; }
}
