#include "HeadphonePresetLibrary.h"
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <filesystem>
#endif
namespace xtc::headphone_presets
{
bool publishNew(const juce::File& staged,const juce::File& destination)
{
#if JUCE_WINDOWS
    return MoveFileExW(staged.getFullPathName().toWideCharPointer(),destination.getFullPathName().toWideCharPointer(),MOVEFILE_WRITE_THROUGH)!=FALSE;
#else
    std::error_code error;
    std::filesystem::create_hard_link(staged.getFullPathName().toStdString(),destination.getFullPathName().toStdString(),error);
    if(error)return false;
    staged.deleteFile();return true;
#endif
}
}
