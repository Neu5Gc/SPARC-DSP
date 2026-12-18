#pragma once
#include <atomic>
#include <string>
namespace xtc::avr
{
// Reject legacy service and elevation flags without executing them.
inline int bootstrapMain(const std::wstring&) { return 1; }
inline int accessServiceMain() { return 1; }
void* openInput(const std::atomic<bool>& stop, std::string& error);
}
