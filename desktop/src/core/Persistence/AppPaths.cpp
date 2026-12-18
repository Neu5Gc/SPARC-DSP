#include "UxLabProfile.h"
#include "AppPaths.h"

#include <mutex>

namespace xtc::app_paths
{
namespace
{
constexpr auto sharedDataDirectory = "SPARC DSP";
constexpr auto legacySharedDataDirectory = "XTC";
constexpr auto settingsDirectory = "Settings";
constexpr auto processorLegacyDataDirectory = "XTC Processor";

std::once_flag legacySharedDataMigrationFlag;

void copyDirectoryContentsWithoutOverwrite (const juce::File& sourceDirectory, const juce::File& targetDirectory)
{
    if (! sourceDirectory.isDirectory())
        return;

    targetDirectory.createDirectory();

    for (const auto& sourceChild : sourceDirectory.findChildFiles (juce::File::findFilesAndDirectories, false))
    {
        const auto targetChild = targetDirectory.getChildFile (sourceChild.getFileName());

        if (sourceChild.isDirectory())
        {
            copyDirectoryContentsWithoutOverwrite (sourceChild, targetChild);
            continue;
        }

        if (! targetChild.existsAsFile())
        {
            targetChild.getParentDirectory().createDirectory();
            sourceChild.copyFileTo (targetChild);
        }
    }
}

void migrateLegacySharedDataDirectoryOnce()
{
    std::call_once (legacySharedDataMigrationFlag,
                    []
                    {
                        copyDirectoryContentsWithoutOverwrite (getLegacySharedDataDirectory(),
                                                               getRoamingDataDirectory().getChildFile (sharedDataDirectory));
                    });
}
}

juce::String sharedDataDirectoryName()
{
    return sharedDataDirectory;
}

juce::String legacySharedDataDirectoryName()
{
    return legacySharedDataDirectory;
}

juce::String settingsDirectoryName()
{
    return settingsDirectory;
}

juce::String processorLegacyDataDirectoryName()
{
    return processorLegacyDataDirectory;
}

juce::String settingsFolderName()
{
    return ux_lab::dataRoot().getChildFile (settingsDirectory).getFullPathName();
}

juce::File getRoamingDataDirectory()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
}

juce::File getSharedDataDirectory()
{
    // Lab profiles never import baseline or legacy user data.
    auto directory = ux_lab::dataRoot();
    directory.createDirectory();
    return directory;
}

juce::File getSharedSettingsDirectory()
{
    auto directory = getSharedDataDirectory().getChildFile (settingsDirectory);
    directory.createDirectory();
    return directory;
}

juce::File getLegacySharedDataDirectory()
{
    return getRoamingDataDirectory().getChildFile (legacySharedDataDirectory);
}

juce::File getLegacySharedSettingsDirectory()
{
    return getLegacySharedDataDirectory().getChildFile (settingsDirectory);
}

juce::File getLegacyProcessorDataDirectory()
{
    return getRoamingDataDirectory().getChildFile (processorLegacyDataDirectory);
}
}
