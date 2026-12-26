// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Persistence/PlaybackOutputStateSerializer.h"
#include "Routing/CorrectionRows.h"
#include "Routing/LinkGroupOperations.h"
#include "Routing/OutputPortOrder.h"
#include "Routing/RewEqImport.h"
#include "Spatialization/SpatialOutputRouting.h"

#include <cmath>
#include <map>
#include <utility>

using namespace sparc::test;

namespace
{
int hostOf (const std::vector<xtc::LinkGroup>& groups, int channel)
{
    const auto index = xtc::findLinkGroupIndex (groups, xtc::ChannelLayer::hardwareOutput, channel);
    return index < 0 ? -1 : groups[(size_t) index].hostChannel;
}

// Channel 1 leaves the two-member group of host 0, which removes that group and
// shifts the others. It must still join the group that the user chose.
void joinsChosenHostAfterItsOldGroupDisappears()
{
    for (const int wanted : { 2, 4 })
    {
        std::vector<xtc::LinkGroup> groups;
        for (const int host : { 0, 2, 4 })
            xtc::createLinkGroup (groups, xtc::ChannelLayer::hardwareOutput, host);
        xtc::addChannelToLinkGroup (groups, 0, 1);
        const auto target = xtc::findLinkGroupIndex (groups, xtc::ChannelLayer::hardwareOutput, wanted);
        xtc::addChannelToLinkGroup (groups, target, 1);
        checkNear (hostOf (groups, 1), wanted, 0, "Host after joining " + std::to_string (wanted));
    }
}

juce::String filterWithGain (const juce::String& gain)
{ return "Filter 1: ON PK Fc 1000 Hz Gain " + gain + " dB Q 1.41"; }

void readsEqNumbersStrictly()
{
    const std::pair<const char*, double> accepted[] {
        { "3", 3 }, { "+3.5", 3.5 }, { "-3.5", -3.5 }, { ".5", .5 }, { "5.", 5 }, { "0", 0 }, { "-0.0", 0 },
        { "1e1", 10 }, { "+1.5E+1", 15 }, { "1e-3", .001 }, { "-12.345678901234567", -12.345678901234567 } };
    for (const auto& [text, value] : accepted)
    {
        const auto result = xtc::importRewEqText (filterWithGain (text));
        check (result.success, std::string (text) + ": " + result.error.toStdString());
        checkNear (result.config.peqBands.front().gainDb, value, 0, text);
    }
    for (const auto* text : { "", ".", "-", "+", "+-5", "--5", "1,5", "1.5abc", "1.2.3", "1e", "1e+", "1e5000", "1e999999999999",
                              "0x10", "inf", "nan", "-inf", "1e400", "5dB", "\xd9\xa3" })
        check (! xtc::importRewEqText (filterWithGain (juce::String::fromUTF8 (text))).success, std::string ("Accepted ") + text);
}

void eqTextRoundTripsExactly()
{
    xtc::ChannelDspConfig config;
    config.gainDb = -6.1;
    config.peqBands.clear();
    juce::Random random (20261225);
    for (int i = 0; i < 24; ++i)
    {
        xtc::PeqBandConfig band;
        band.frequencyHz = 10.0 * std::pow (2000.0, random.nextDouble());
        band.gainDb = -24.0 + 48.0 * random.nextDouble();
        band.q = 0.1 + 20.0 * random.nextDouble();
        config.peqBands.push_back (band);
    }
    const auto result = xtc::importRewEqText (xtc::exportPeqText (config));
    check (result.success && result.config.peqBands.size() == config.peqBands.size(), result.error.toStdString());
    checkNear (result.config.gainDb, config.gainDb, 0, "Preamp");
    for (size_t i = 0; i < config.peqBands.size(); ++i)
    {
        checkNear (result.config.peqBands[i].frequencyHz, config.peqBands[i].frequencyHz, 0, "Frequency");
        checkNear (result.config.peqBands[i].gainDb, config.peqBands[i].gainDb, 0, "Gain");
        checkNear (result.config.peqBands[i].q, config.peqBands[i].q, 0, "Q");
    }
}

// The layout that REW writes with "Export filter settings as text".
juce::String rewFile (const juce::String& notes, const juce::String& title, const juce::String& beforeHeader = {},
                      const juce::String& beforeNotes = {})
{
    return "Filter Settings file\n" + beforeHeader + "\nRoom EQ V5.31.3\nDated: 12 Mar 2026 21:14:05\n" + beforeNotes + "\nNotes:" + notes
         + "\n\nEqualiser: Generic\n" + title + "\nFilter  1: ON  PK       Fc   60.00 Hz  Gain   6.00 dB  Q  1.410\n"
           "Filter  2: ON  None\n";
}

void rewNotesStayText()
{
    for (const auto* notes : { "", "preamp was -6", "\nPreamp was -6 dB", "\npreamp: was at -6 dB before", "\nPreamp: -6", "\nDevice: UMIK",
                               "\nChannel: left seat\nCopy: of last week\nInclude: sub next time\nDelay: none",
                               "\nFilter: on the air conditioner, it hums", "\nfilters: see below", "\nIf: windows are open, measure again",
                               "\nPreamp: 30 dB" })
        for (const auto* title : { "L Mar 12", "Channel: L", "Preamp: tube", "Include: sub", "" })
        {
            const auto result = xtc::importRewEqText (rewFile (notes, title));
            const auto what = std::string (notes) + " / " + title;
            check (result.success, what + ": " + result.error.toStdString());
            check (result.importedBandCount == 2 && ! result.importedPreamp && result.config.gainDb == 0.0, "Notes changed the EQ: " + what);
        }
    check (xtc::importRewEqText (rewFile ("", "L", "", "Device: UMIK-1\nTarget level: 75.0 dB\nSome later REW header: 3\n")).success, "Unknown header line");
}

void rewFilterMetadata()
{
    for (const auto& text : { rewFile ("", "Filter test"),
                              rewFile ("\nFilter placement", "L"),
                              rewFile ("", "Filter placement on the left wall"),
                              rewFile ("\nFilter placement: on the left wall", "L"),
                              rewFile ("", "L", "", "Filter placement: left wall\n"),
                              rewFile ("", "FiLtEr\tcomparison: seat 2") })
    {
        const auto result = xtc::importRewEqText (text);
        check (result.success, result.error.toStdString() + " in " + text.toStdString());
        check (result.importedBandCount == 2 && ! result.importedPreamp, "Metadata changed the band count or preamp");
        checkNear (result.config.peqBands.front().frequencyHz, 60, 0, "First filter after metadata");
        checkNear (result.config.peqBands.front().gainDb, 6, 0, "Gain after metadata");
    }
}

void rewPreamp()
{
    const auto same = [] (const juce::String& text, double gain, int bands, const std::string& what)
    {
        const auto result = xtc::importRewEqText (text);
        check (result.success, what + ": " + result.error.toStdString());
        check (result.importedPreamp, what + ": the preamp is lost");
        checkNear (result.config.gainDb, gain, 1e-12, what);
        checkNear (result.importedBandCount, bands, 0, what + " bands");
    };
    same (rewFile ("", "L", "Preamp: -6 dB\n"), -6, 2, "Above the REW header");
    same (rewFile ("", "L", "", "preamp:  -6.5  db\n"), -6.5, 2, "Inside the REW header");
    same (rewFile ("\nPreamp: -4.5 dB", "L"), -4.5, 2, "Below the notes");
    same (rewFile ("", "L\nPreamp: -3 dB"), -3, 2, "Below the title");
    same (rewFile ("", "Preamp: -3 dB"), -3, 2, "In place of the title");
    same (rewFile ("", "L", "Preamp: -6 dB\n") + "Preamp: -1 dB\n", -7, 2, "Two preamps add up, as in Equalizer APO");
    same (rewFile ("", "L", "Preamp: +2 dB\n"), 2, 2, "Positive preamp");
    same ("Filter Settings file\nRoom EQ V5.31\nPreamp: -6 dB\nFilter 1: ON PK Fc 60 Hz Gain 6 dB Q 1.41\n", -6, 1, "Short header");
    same ("Room EQ V5.31\nPreamp: -6 dB\nFilter 1: ON PK Fc 60 Hz Gain 6 dB Q 1.41\n", -6, 1, "No first line");
    same ("Filter Settings file\nPreamp: -6 dB\nFilter: ON PK Fc 60 Hz Gain 6 dB Q 1.41\nFilter: OFF PK Fc 90 Hz Gain 6 dB Q 1.41\n", -6, 2, "Filters without a number");
    const auto unnumbered = xtc::importRewEqText ("Filter Settings file\nFilter: ON None\nFilter: ON LS Q Fc 90 Hz Gain 6 dB Q 1.41\n");
    check (unnumbered.success && unnumbered.importedBandCount == 2, "Unnumbered filters only: " + unnumbered.error.toStdString());
}

void rewCommandsStayRefused()
{
    const std::pair<juce::String, int> refused[] {
        { "Filter Settings file\nInclude: other.txt\nChannel: L\nFilter 1: ON PK Fc 60 Hz Gain 6 dB Q 1.41\n", 2 },
        { rewFile ("", "L", "Include: other.txt\n"), 2 },
        { rewFile ("", "L", "", "Channel: L\n"), 5 },
        { rewFile ("", "L\nCopy: L=R"), 10 },
        { rewFile ("", "L\nGraphicEQ: 25 -3; 40 2"), 10 },
        { rewFile ("", "L\nConvolution: room.wav"), 10 },
        { rewFile ("", "L", "Delay: 10 ms\n"), 2 },
        { rewFile ("", "L", "Preamp: -6\n"), 2 },
        { rewFile ("", "L", "Preamp: -6,5 dB\n"), 2 },
        { rewFile ("", "L", "Preamp: -300 dB\n"), 2 },
        { rewFile ("", "L") + "Channel: R\n", 12 },
        { rewFile ("", "L") + "plain text\n", 12 },
        { rewFile ("", "L\nFilter 1 ON PK Fc 100 Hz Gain -4 dB Q 1"), 10 },
        { rewFile ("", "Filter x: ON PK Fc 100 Hz Gain -4 dB Q 1"), 9 },
        { rewFile ("", "FilterX: ON PK Fc 100 Hz Gain -4 dB Q 1"), 9 },
        { rewFile ("", "Filter test\nFilterX: OFF None"), 10 },
        { rewFile ("", "Filter test\nChannel: R"), 10 },
        { rewFile ("", "Filter ON PK Fc 60 Hz Gain 6 dB Q 1"), 9 },
        { rewFile ("", "Filter X ON None"), 9 },
        { rewFile ("\nFilter x: ON PK Gain 6 dB Q 1", "L"), 7 },
        { rewFile ("", "L", "", "Filter\t2x: ON None\n"), 5 },
        { rewFile ("", "Filter placement\nFilter 2 ON None"), 10 },
        { rewFile ("", "L") + "Filter test\n", 12 },
        { "Filter Settings file\nPreamp: -6 dB\nfIlTeRbAd2:\toFf None\nFilter 1: ON None\n", 3 },
        { "Filter Settings file\nPreamp: -6 dB\nFiLtEr\t1 ON None\nFilter 2: OFF None\n", 3 },
        { "Filter Settings file\nEqualiser: Generic\nFilter: ON PK Gain 6 dB\nFilter 2: OFF None\n", 3 },
        { "Filter Settings file\nFilter: ON BP Fc 60 Hz\nFilter 1: ON PK Fc 60 Hz Gain 6 dB Q 1.41\n", 2 },
        { "Filter Settings file\nFilter: ON PK Gain 6 dB\nFilter 1: ON PK Fc 60 Hz Gain 6 dB Q 1.41\n", 2 } };
    for (const auto& [text, line] : refused)
    {
        const auto result = xtc::importRewEqText (text);
        check (! result.success, "Accepted: " + text.toStdString());
        check (result.error.startsWith (juce::String (line) + juce::String::fromUTF8 ("번째 줄")), "Line of the message: " + result.error.toStdString() + " in " + text.toStdString());
        check (result.config.peqBands.size() == xtc::ChannelDspConfig{}.peqBands.size() && ! result.importedPreamp && result.importedBandCount == 0, "Partial result");
    }
}


juce::String deviceList (const juce::String& name, const std::vector<int>& channels)
{
    juce::String id = "Fake|" + name + "|outputs:";
    for (const int c : channels) id << c << ",";
    return id + ";";
}
xtc::PlaybackOutputState emptyOutputs (int rows)
{
    xtc::PlaybackOutputState state;
    state.layout.outputChannels.resize ((size_t) rows);
    for (auto& o : state.layout.outputChannels) o.role = xtc::OutputRole::none;
    for (auto& bank : state.banks) { bank.routing.outputChannels = state.layout.outputChannels; bank.includedSubCount = bank.includedTrCount = 0; }
    return state;
}
// Gives one row recognisable content in the shared layout and in both banks.
void mark (xtc::PlaybackOutputState& state, int row, double value)
{
    auto& layout = state.layout.outputChannels[(size_t) row];
    layout.role = xtc::OutputRole::speaker; layout.speakerPosition = "SPK" + juce::String (value);
    for (int b = 0; b < 2; ++b)
    { state.banks[(size_t) b].routing.outputChannels[(size_t) row].dsp.gainDb = -value - 100 * b; state.banks[(size_t) b].trDb[(size_t) row] = -value / 100; }
}

// The model knows only ports. Whatever belongs to a port has to be found on that
// port again, or nowhere, for any order of channel lists and confirmations.
void portModel()
{
    int confirmed = 0, shifted = 0;
    for (int seed = 1; seed <= 400; ++seed)
    {
        juce::Random random (seed);
        const int ports = 4 + random.nextInt (9);
        auto state = emptyOutputs (0);
        std::map<juce::String, double> content;
        std::map<juce::String, juce::String> route, link; // destination -> source, member -> host
        juce::String ears[2]; double next = 1;
        for (int step = 0; step < 12; ++step)
        {
            // One interface, now and then with a second one beside it.
            std::vector<int> first, second;
            for (int c = 0; c < ports; ++c) { if (random.nextInt (3)) first.push_back (c); if (! random.nextInt (3)) second.push_back (c); }
            if (first.empty()) first.push_back (random.nextInt (ports));
            auto topology = deviceList ("Main", first);
            if (random.nextInt (3) == 0 && ! second.empty()) topology << deviceList ("Aux", second);
            else if (random.nextBool()) topology << "Fake|unavailable;";
            const auto list = xtc::outputDevicePorts (topology);
            shifted += xtc::orderOutputs (state, topology).changes (state.layout.outputChannels.size());
            xtc::alignOutputs (state, topology, true); ++confirmed;
            state.banks[(size_t) random.nextInt (2)].topology = topology;
            const auto where = "Seed " + std::to_string (seed) + " step " + std::to_string (step) + ": ";
            const int rows = (int) state.layout.outputChannels.size();
            check (rows <= 32 && rows >= list.size() && state.ports.size() == (size_t) rows, where + "rows");
            for (const auto& bank : state.banks)
                check ((int) bank.routing.outputChannels.size() == rows && (bank.topology.isEmpty() || xtc::port_order::names (state.ports, xtc::outputDevicePorts (bank.topology))),
                       where + "a confirmation refers to another order");
            const auto at = [&] (int row) { return state.ports[(size_t) row].joinIntoString ("+"); };
            for (int i = 0; i < list.size(); ++i) checkText (at (i), list[i], where + "output " + std::to_string (i + 1));
            std::map<juce::String, double> found;
            for (int row = 0; row < rows; ++row)
            {
                const auto& layout = state.layout.outputChannels[(size_t) row];
                const double value = layout.role == xtc::OutputRole::none ? 0 : layout.speakerPosition.substring (3).getDoubleValue();
                if (value != 0) found[at (row)] = value;
                for (int b = 0; b < 2; ++b)
                {
                    checkNear (state.banks[(size_t) b].routing.outputChannels[(size_t) row].dsp.gainDb, value == 0 ? 0 : -value - 100 * b, 0, where + "correction and role are apart");
                    checkNear (state.banks[(size_t) b].trDb[(size_t) row], -value / 100, 0, where + "tactile level");
                }
            }
            check (found == content, where + "a port lost or received another port's settings");
            const auto& bank = state.banks[0];
            for (int side = 0; side < 2; ++side)
            {
                const int row = side ? state.banks[1].headphoneRight : state.banks[1].headphoneLeft;
                checkText (row < 0 ? juce::String() : at (row), ears[side], where + "ear");
            }
            check (bank.customRoutes.size() == route.size(), where + "route count");
            for (const auto& r : bank.customRoutes) checkText (at (r.input), route[at (r.output)], where + "route source");
            check (bank.routing.linkGroups.size() == link.size(), where + "link count");
            for (const auto& g : bank.routing.linkGroups) checkText (at (g.hostChannel), link[at (g.memberChannels[1])], where + "link host");

            // Edits reach the connected outputs only.
            const auto pick = [&] { return random.nextInt (list.size()); };
            for (int n = 0; n < 2; ++n) { const int row = pick(); mark (state, row, next); content[at (row)] = next++; }
            if (list.size() > 1)
            {
                const int a = pick(), b = (a + 1) % list.size();
                if (random.nextBool()) { state.banks[1].headphoneLeft = a; state.banks[1].headphoneRight = b; ears[0] = at (a); ears[1] = at (b); }
                if (! route.count (at (b))) { state.banks[0].customRoutes.push_back ({ a, b, 0.5f }); route[at (b)] = at (a); }
                if (! link.count (at (b))) { state.banks[0].routing.linkGroups.push_back ({ xtc::ChannelLayer::hardwareOutput, a, { a, b }, 0 }); link[at (b)] = at (a); }
            }
            if (random.nextInt (4) == 0)
            {
                xtc::PlaybackOutputState reopened;
                check (xtc::persistence::deserialisePlaybackOutputs (xtc::persistence::serialisePlaybackOutputs (state), reopened), where + "reopen");
                check (reopened.ports == state.ports, where + "stored ports"); state = std::move (reopened);
            }
        }
    }
    check (confirmed == 4800 && shifted > 2000, "The model hardly shifted anything: " + std::to_string (shifted));
}

// Another interface takes the rows over in their order. The first one finds its own again.
void portReplacement()
{
    auto state = emptyOutputs (4);
    const auto eight = deviceList ("Eight", { 1, 2, 5, 7 }), other = deviceList ("Other", { 0, 1, 2, 3, 4 });
    xtc::alignOutputs (state, eight, true); state.banks[0].topology = state.banks[1].topology = eight;
    for (int i = 0; i < 4; ++i) mark (state, i, i + 1);
    xtc::alignOutputs (state, other, true);
    for (int i = 0; i < 4; ++i) checkNear (state.banks[0].routing.outputChannels[(size_t) i].dsp.gainDb, -1 - i, 0, "Replacement");
    check (state.layout.outputChannels.size() == 5 && state.layout.outputChannels[4].role == xtc::OutputRole::none, "Fifth output");
    checkText (state.banks[1].topology, eight, "The first interface is still confirmed");
    // Now a lower channel of the first interface: its rows shift, so the other one has to ask again.
    const auto more = deviceList ("Eight", { 0, 1, 2, 5, 7 });
    state.banks[0].topology = other;
    xtc::alignOutputs (state, more, true);
    for (int i = 0; i < 4; ++i) checkNear (state.banks[0].routing.outputChannels[(size_t) i + 1].dsp.gainDb, -1 - i, 0, "First interface again");
    check (state.banks[0].topology.isEmpty(), "A stale confirmation");
    checkText (state.banks[1].topology, more, "The same channels on the same interface");

    // Both at once: a row belongs to one of them, and the other gets empty rows.
    state = emptyOutputs (2);
    const auto left = deviceList ("Eight", { 0, 1 }), right = deviceList ("Other", { 0, 1 });
    xtc::alignOutputs (state, left, true); mark (state, 0, 1); xtc::alignOutputs (state, right, true);
    xtc::alignOutputs (state, left + right, true);
    check (state.layout.outputChannels.size() == 4 && state.layout.outputChannels[2].role == xtc::OutputRole::none, "One row plays on two interfaces");
    mark (state, 2, 7); xtc::alignOutputs (state, right, true);
    checkNear (state.banks[0].routing.outputChannels[0].dsp.gainDb, -7, 0, "Second interface alone");
    xtc::alignOutputs (state, left, true); checkNear (state.banks[0].routing.outputChannels[0].dsp.gainDb, -1, 0, "First interface alone");

    // An interface that is only unplugged keeps its rows while the other one grows.
    state = emptyOutputs (4);
    const auto both = deviceList ("A", { 0, 1 }) + deviceList ("B", { 0, 1 });
    xtc::alignOutputs (state, both, true); for (int i = 0; i < 4; ++i) mark (state, i, i + 1);
    xtc::alignOutputs (state, deviceList ("A", { 0, 1, 2 }) + "Fake|unavailable;", true);
    check (state.layout.outputChannels[2].role == xtc::OutputRole::none, "The new channel plays a speaker of the unplugged interface");
    xtc::alignOutputs (state, both, true);
    for (int i = 0; i < 4; ++i) checkNear (state.banks[0].routing.outputChannels[(size_t) i].dsp.gainDb, -1 - i, 0, "Both interfaces");
    // A new channel must not evict an unplugged correction at the row limit.
    state = emptyOutputs (30); std::vector<int> thirty; for (int i = 0; i < 30; ++i) thirty.push_back (i);
    xtc::alignOutputs (state, deviceList ("A", thirty), true); for (int i = 0; i < 30; ++i) mark (state, i, i + 1);
    const auto overflow = deviceList ("A", { 30, 31, 32, 33, 0 });
    const auto snapshot = [&] { return juce::JSON::toString (xtc::persistence::serialisePlaybackOutputs (state)); };
    const auto before = snapshot();
    check (xtc::alignOutputs (state, overflow, true).isNotEmpty(), "Silently dropped corrections at the row limit");
    checkText (snapshot(), before, "Refused layout changed the stored rows");
    check (xtc::applyHeadphoneOutputs (state, overflow, 0, 1, true).isNotEmpty(), "Headphones evicted a correction");
    checkText (snapshot(), before, "Refused headphone change altered the banks");
    check (xtc::alignOutputs (state, deviceList ("A", { 30, 31, 0 }), true).isEmpty(), "Exactly 32 rows should fit");
    check (state.layout.outputChannels.size() == 32, "Row limit");
    for (int i = 0; i < 30; ++i)
        checkNear (state.banks[0].routing.outputChannels[(size_t) i + 2].dsp.gainDb, -1 - i, 0, "Known channel at the limit");

    // A disabled layout role alone is insufficient to declare a row disposable.
    for (int kind = 0; kind < 6; ++kind)
    {
        state = emptyOutputs (30);
        xtc::alignOutputs (state, deviceList ("A", thirty), true);
        for (int i = 0; i < 29; ++i) mark (state, i, i + 1);
        auto& phones = state.banks[1];
        auto& row = phones.routing.outputChannels.back();
        if (kind == 1) row.dsp.gainDb = -3;
        if (kind == 2) row.convolution = { xtc::InputConvolutionMode::customFile, "keep.wav", -1 };
        if (kind == 3) phones.headphoneLeft = 29;
        if (kind == 5) state.layout.outputChannels.back().dsp.delayMs = 2;
        if (kind == 4)
        {
            xtc::createLinkGroup (phones.routing.linkGroups, xtc::ChannelLayer::hardwareOutput, 0);
            xtc::addChannelToLinkGroup (phones.routing.linkGroups, 0, 29);
        }
        const auto original = snapshot();
        const auto reason = xtc::alignOutputs (state, deviceList ("A", { 30, 31, 32, 0 }), true);
        check (reason.isEmpty() == (kind == 0), "Incorrect row reuse, case " + std::to_string (kind));
        if (kind) checkText (snapshot(), original, "Configured row lost");
    }
}

void wideHeadphoneDevice()
{
    for (const int rows : { 2, 8 })
    {
        auto state = emptyOutputs (rows);
        state.layout.outputChannels[0].role = xtc::OutputRole::lfe;
        state.banks[1].includeSubs = true;
        state.banks[1].includedSubCount = 1;
        std::vector<int> channels;
        for (int i = 0; i < rows; ++i) channels.push_back (i);
        xtc::alignOutputs (state, deviceList ("A", channels), true);
        for (int i = rows; i < 64; ++i) channels.push_back (i);
        const auto topology = deviceList ("A", channels);
        const auto order = xtc::orderOutputs (state, topology);
        check (order.connected == 32 && order.source.size() >= (size_t) order.connected, "Unsafe 64-channel preview");
        const auto preview = xtc::headphoneOptionals (state, order, 30, 31);
        check (preview.subs == 1 && !preview.overlaps, "The SUB disappeared on a wide device");
        check (xtc::headphoneOptionals (state, order, 0, 31).overlaps, "The SUB can be stolen by an ear");
        check (xtc::applyHeadphoneOutputs (state, topology, 31, 32, true).isNotEmpty(), "Accepted an uncontrollable ear");
        check (xtc::applyHeadphoneOutputs (state, topology, 30, 31, true).isEmpty(), "Last controllable pair was refused");
        xtc::adoptOutputPorts (state, topology, true);
        checkText (state.banks[1].topology, topology, "A wide device lost its confirmation");
        const auto refreshed = xtc::headphoneOptionals (state, xtc::orderOutputs (state, topology), 30, 31);
        check (!refreshed.changes && refreshed.subs == 1, "Refreshing the wide device changed the assignment");
    }
}

void wideDocumentPortOrder()
{
    for (const int rows : { 33, 64, 128 })
    {
        auto state = emptyOutputs (rows);
        std::vector<int> channels;
        for (int i = 0; i < rows; ++i) channels.push_back (i);
        const auto all = deviceList ("Wide", channels);
        check (xtc::alignOutputs (state, all, true).isEmpty(), "First assignment of a wide document");
        check (xtc::port_order::names (state.ports, xtc::outputDevicePorts (all)), "Only a prefix of the ports was saved");
        for (auto& bank : state.banks)
        {
            bank.topology = all;
            bank.routing.outputChannels[0].dsp.gainDb = -2;
            bank.routing.outputChannels[32].convolution = { xtc::InputConvolutionMode::customFile, "keep.wav", -1 };
        }
        const auto snapshot = [&] { return juce::JSON::toString (xtc::persistence::serialisePlaybackOutputs (state)); };
        const auto original = snapshot();
        check (xtc::alignOutputs (state, all, true).isEmpty(), "Unchanged wide document was refused");
        checkText (snapshot(), original, "Reconfirming the wide document changed it");
        for (const int disabled : { 0, rows - 2 })
        {
            auto fewer = channels;
            fewer.erase (fewer.begin() + disabled);
            const auto shifted = deviceList ("Wide", fewer);
            check (xtc::orderOutputs (state, shifted).error.isNotEmpty(), "Unsafe wide port preview");
            check (xtc::alignOutputs (state, shifted, true).isNotEmpty(), "A shifted port took over another correction");
            checkText (snapshot(), original, "Refused port shift mutated the document");
            check (xtc::applyHeadphoneOutputs (state, shifted, 0, 1, true).isNotEmpty(), "Shifted headphones were confirmed");
            checkText (snapshot(), original, "Refused headphones mutated the document");
        }
    }
}

// Projects without the stored ports keep their old reading; broken entries are refused.
void portsInProjects()
{
    using namespace xtc::persistence;
    const auto old = deviceList ("Eight", { 0, 1, 2 }), now = deviceList ("Eight", { 1, 2, 3 });
    for (const bool other : { false, true })
    {
        auto state = emptyOutputs (3); for (int i = 0; i < 3; ++i) mark (state, i, i + 1);
        state.banks[other ? 1 : 0].topology = old; state.banks[0].customRoutes = { { 0, 2, 1.0f } };
        auto json = serialisePlaybackOutputs (state);
        check (! json.hasProperty ("outputPorts"), "An unknown order was written");
        xtc::PlaybackOutputState opened;
        check (deserialisePlaybackOutputs (json, opened) && opened.ports.empty(), "Old project");
        xtc::alignOutputs (opened, now, true);
        checkNear (opened.banks[0].routing.outputChannels[0].dsp.gainDb, -2, 0, "Channel 2"); checkNear (opened.banks[0].routing.outputChannels[3].dsp.gainDb, -1, 0, "Channel 1");
        checkNear (opened.banks[0].customRoutes[0].input, 3, 0, "Route source"); checkNear (opened.banks[0].customRoutes[0].output, 1, 0, "Route destination");
        json = serialisePlaybackOutputs (opened); xtc::PlaybackOutputState again;
        check (deserialisePlaybackOutputs (json, again) && again.ports == opened.ports, "New project");
        for (const juce::var& broken : { juce::var (3), juce::var (juce::Array<juce::var> { "x" }), juce::var (juce::Array<juce::var> { juce::Array<juce::var> { 1 } }) })
        { json.getDynamicObject()->setProperty ("outputPorts", broken); check (! deserialisePlaybackOutputs (json, again), "Broken ports accepted"); }
    }
    // A modern document with missing or ambiguous names cannot use the legacy fallback.
    {
        auto state = emptyOutputs (3);
        state.banks[0].topology = old;
        auto json = serialisePlaybackOutputs (state);
        json.getDynamicObject()->setProperty ("outputPorts", juce::Array<juce::var>{});
        xtc::PlaybackOutputState opened;
        check (deserialisePlaybackOutputs (json, opened), "Empty mapping");
        xtc::adoptOutputPorts (opened, old, true);
        check (opened.banks[0].topology.isEmpty(), "Empty modern mapping retained a confirmation");
        xtc::adoptOutputPorts (state, old, true);
        state.ports[1].add (state.ports[0][0]);
        xtc::adoptOutputPorts (state, old, true);
        check (state.banks[0].topology.isEmpty(), "One physical port confirmed on two rows");
    }
    // Stored ports that contradict a confirmation: it holds for no row, also not after the rows moved.
    for (const bool other : { false, true })
    {
        auto mixed = emptyOutputs (3); for (int i = 0; i < 3; ++i) mark (mixed, i, i + 1);
        const auto names = xtc::outputDevicePorts (old);
        for (const int p : { 2, 0, 1 }) mixed.ports.push_back (juce::StringArray (names[p]));
        mixed.banks[other ? 1 : 0].topology = old;
        xtc::alignOutputs (mixed, old, true);
        check (mixed.banks[other ? 1 : 0].topology.isEmpty(), "A contradicting confirmation still holds");
        checkNear (mixed.banks[0].routing.outputChannels[2].dsp.gainDb, -1, 0, "Settings of the third channel");
    }
    // One SUB is chosen and the first of two is gone. When it returns, the count means another output.
    for (const bool plays : { false, true })
    {
        auto subs = emptyOutputs (3); const auto fewer = deviceList ("Eight", { 1, 2 });
        for (const int i : { 0, 2 }) { subs.layout.outputChannels[(size_t) i].role = xtc::OutputRole::lfe; for (auto& bank : subs.banks) bank.routing.outputChannels[(size_t) i].role = xtc::OutputRole::lfe; }
        xtc::alignOutputs (subs, old, true); xtc::alignOutputs (subs, fewer, true);
        subs.banks[0].includeSubs = plays; subs.banks[0].includedSubCount = 1; subs.banks[0].topology = fewer;
        check (xtc::playbackOptionalUsed (subs, xtc::PlaybackOutputType::speakers, 1) == plays, "The remaining SUB plays");
        xtc::alignOutputs (subs, old, true);
        check ((subs.banks[0].topology == old) != plays, plays ? "Another SUB starts without a confirmation" : "A SUB that is off asks for a confirmation");
    }
    // Confirmed for the connected list by the other output: its ears stay, the speakers follow their channels.
    auto state = emptyOutputs (3); for (int i = 0; i < 3; ++i) mark (state, i, i + 1);
    state.banks[0].topology = old; state.banks[1].topology = now; state.banks[1].headphoneLeft = 1; state.banks[1].headphoneRight = 2;
    xtc::alignOutputs (state, now, true);
    check (state.banks[1].headphoneLeft == 1 && state.banks[1].headphoneRight == 2 && state.banks[1].topology == now, "The connected headphones moved");
    checkNear (state.banks[1].routing.outputChannels[1].dsp.gainDb, -102, 0, "Ear correction");
    checkText (state.layout.outputChannels[0].speakerPosition, "SPK2", "Speaker on channel 2"); checkText (state.layout.outputChannels[1].speakerPosition, "SPK3", "Speaker on channel 3");
    check (state.banks[0].topology.isEmpty(), "The speakers need no confirmation");

    // An older file uses row 2 as a SUB in both banks on different ports.
    // Opening on the headphone device cannot infer one mapping for both banks.
    auto legacy = emptyOutputs (3);
    legacy.selected = xtc::PlaybackOutputType::headphones;
    legacy.layout.outputChannels[2].role = xtc::OutputRole::lfe;
    for (auto& bank : legacy.banks)
    {
        bank.routing.outputChannels = legacy.layout.outputChannels;
        bank.includeSubs = true;
        bank.includedSubCount = 1;
    }
    legacy.banks[0].topology = old;
    legacy.banks[0].routing.outputChannels[2].dsp.gainDb = -6;
    legacy.banks[1].topology = now;
    legacy.banks[1].headphoneLeft = 0;
    legacy.banks[1].headphoneRight = 1;
    xtc::adoptOutputPorts (legacy, now, true);
    checkText (legacy.banks[0].topology, old, "Opening on headphones forgot the speaker ports");
    xtc::PlaybackOutputState reopened;
    check (deserialisePlaybackOutputs (serialisePlaybackOutputs (legacy), reopened), "Reopening a legacy SUB project");
    check (reopened.ports.empty() && reopened.banks[0].topology == old && reopened.banks[1].topology == now,
           "Saving collapsed two unresolved port orders into one");
    checkNear (reopened.banks[0].routing.outputChannels[2].dsp.gainDb, -6, 0, "Legacy SUB correction moved");
}

xtc::PlaybackOutputState randomOutputs (juce::Random& random, const juce::StringArray& list, int rows)
{
    auto state = emptyOutputs (rows); int speakers = 0, subs = 0, tr = 0;
    for (int i = 0; i < rows; ++i)
    {
        auto& o = state.layout.outputChannels[(size_t) i];
        switch (random.nextInt (7))
        {
            case 0: case 1: o.role = xtc::OutputRole::speaker; o.speakerPosition = "SPK" + juce::String (++speakers); break;
            case 2: o.role = xtc::OutputRole::lfe; o.speakerPosition = "SUB" + juce::String (++subs); break;
            case 3: o.role = xtc::OutputRole::tr; o.speakerPosition = "TR"; ++tr; break;
            default: break;
        }
        for (int b = 0; b < 2; ++b)
        {
            auto& row = state.banks[(size_t) b].routing.outputChannels[(size_t) i]; row.role = o.role; row.speakerPosition = o.speakerPosition;
            if (i < list.size()) row.dsp.gainDb = -1 - i - 100 * b;
        }
    }
    for (int b = 0; b < 2; ++b)
    {
        auto& bank = state.banks[(size_t) b]; bank.configured = bank.correctionReviewed = true;
        bank.includedSubCount = random.nextInt (subs + 1); bank.includedTrCount = random.nextInt (tr + 1);
        bank.includeSubs = bank.includedSubCount > 0; bank.includeTr = bank.includedTrCount > 0;
    }
    return state;
}
juce::String randomDevice (juce::Random& random, int ports, bool second)
{
    std::vector<int> main, other;
    for (int c = 0; c < ports; ++c) { if (random.nextInt (3)) main.push_back (c); if (random.nextInt (3) == 0) other.push_back (c); }
    if (main.empty()) main.push_back (random.nextInt (ports));
    const int kind = second ? random.nextInt (5) : 0;
    if (kind == 1 && ! other.empty()) return deviceList ("Main", main) + deviceList ("Aux", other);
    return deviceList (kind == 2 ? "Spare" : "Main", main);
}

// Round 2, finding 1: each output of an old project follows the list on which it was confirmed.
void oldListsModel()
{
    int moved = 0, unknown = 0, kept = 0;
    for (int seed = 1; seed <= 3000; ++seed)
    {
        juce::Random random (seed); const auto where = "Seed " + std::to_string (seed) + ": ";
        const int ports = 3 + random.nextInt (7);
        const juce::String topology[] { randomDevice (random, ports, true), randomDevice (random, ports, true) };
        const juce::StringArray lists[] { xtc::outputDevicePorts (topology[0]), xtc::outputDevicePorts (topology[1]) };
        const int rows = std::max ({ lists[0].size(), lists[1].size(), random.nextInt (ports + 3) });
        auto old = randomOutputs (random, lists[0], rows);
        for (int b = 0; b < 2; ++b)
        {
            old.banks[(size_t) b].topology = topology[b];
            for (int i = 0; i < rows; ++i) old.banks[(size_t) b].routing.outputChannels[(size_t) i].dsp.gainDb = i < lists[b].size() ? -1 - i - 100 * b : 0;
        }
        auto& ears = old.banks[1]; ears.headphoneLeft = random.nextInt (lists[1].size()); ears.headphoneRight = random.nextInt (lists[1].size());
        old.selected = random.nextBool() ? xtc::PlaybackOutputType::headphones : xtc::PlaybackOutputType::speakers;
        bool shared = true;
        for (int i = 0; i < rows; ++i)
            if (xtc::playbackOptionalUsed (old, xtc::PlaybackOutputType::headphones, i) && (i < lists[0].size() ? lists[0][i] : juce::String()) != (i < lists[1].size() ? lists[1][i] : juce::String())) shared = false;
        const int which = random.nextInt (3); const auto now = which < 2 ? topology[which] : randomDevice (random, ports, true);
        auto state = old; xtc::adoptOutputPorts (state, "Fake|unavailable;", true);
        const bool different = lists[0] != lists[1];
        check (state.ports.empty() == different, where + "decided without a device");
        state = old; xtc::adoptOutputPorts (state, now, true);
        const auto connected = xtc::outputDevicePorts (now);
        const bool keepsHeadphones = lists[1] == connected || (lists[0] != connected && old.selected == xtc::PlaybackOutputType::headphones);
        if (!shared && different && keepsHeadphones)
        {
            ++unknown;
            check (state.ports.empty(), where + "invented common ports for incompatible SUB/TR orders");
            for (size_t b = 0; b < 2; ++b)
            {
                checkText (state.banks[b].topology, topology[b], where + "legacy topology lost");
                checkText (xtc::persistence::serialiseRoutingState (state.banks[b].routing),
                           xtc::persistence::serialiseRoutingState (old.banks[b].routing), where + "unresolved rows moved");
            }
            continue;
        }
        const auto size = state.layout.outputChannels.size();
        check (state.ports.size() == size && state.banks[0].routing.outputChannels.size() == size && state.banks[1].routing.outputChannels.size() == size, where + "row counts");
        const auto rowOf = [&] (const juce::String& port) { int at = -1; for (int i = 0; i < (int) size; ++i) if (state.ports[(size_t) i].contains (port)) { check (at < 0, where + "a port has two rows"); at = i; } return at; };
        const bool speakersKnown = shared || ! different || state.banks[0].topology.isNotEmpty();
        for (int i = 0; i < lists[1].size(); ++i)
        {
            const int row = rowOf (lists[1][i]); check (row >= 0, where + "a port of the headphones is unknown");
            checkNear (state.banks[1].routing.outputChannels[(size_t) row].dsp.gainDb, -101 - i, 0, where + "headphone correction");
            check ((ears.headphoneLeft == i) == (state.banks[1].headphoneLeft == row) && (ears.headphoneRight == i) == (state.banks[1].headphoneRight == row), where + "an ear moved");
        }
        if (speakersKnown)
            for (int i = 0; i < lists[0].size(); ++i)
            {
                const int row = rowOf (lists[0][i]); check (row >= 0, where + "a port of the speakers is unknown");
                checkNear (state.banks[0].routing.outputChannels[(size_t) row].dsp.gainDb, -1 - i, 0, where + "speaker correction");
                checkText (state.layout.outputChannels[(size_t) row].speakerPosition, old.layout.outputChannels[(size_t) i].speakerPosition, where + "a speaker moved");
            }
        for (int b = 0; b < 2; ++b)
        {
            const auto& bank = state.banks[(size_t) b];
            check (bank.topology.isEmpty() || xtc::port_order::names (state.ports, lists[b]), where + "a confirmation refers to another order");
            // The connected list keeps its output, unless the other one is confirmed on it as well.
            if (which < 2 && lists[b] == lists[which] && (b == which || ! different)) { checkText (bank.topology, topology[b], where + "the connected output lost its confirmation"); ++kept; }
        }
        if (! shared && different) { ++unknown; check (state.banks[0].topology.isEmpty() || state.banks[1].topology.isEmpty(), where + "two confirmations that contradict each other"); }
        moved += xtc::orderOutputs (state, now).changes (size);
        // The saved project keeps the decision.
        xtc::PlaybackOutputState again; check (xtc::persistence::deserialisePlaybackOutputs (xtc::persistence::serialisePlaybackOutputs (state), again) && again.ports == state.ports, where + "reopen");
    }
    check (moved > 300 && unknown > 300 && kept > 1000, "Too few cases: " + std::to_string (moved) + " " + std::to_string (unknown) + " " + std::to_string (kept));
}

// Round 2, finding 2. The two pages by their rules: the page of the headphones offers
// every pair of connected outputs, the layout page every assignment of connected outputs.
struct Pages
{
    xtc::PlaybackOutputState state; juce::String topology;
    int connected() const { return xtc::outputDevicePorts (topology).size(); }
    juce::String error() const { return xtc::playbackOutputSetupError (state, connected(), topology); }
    bool ears() const { const auto& b = state.banks[1]; return b.headphoneLeft >= 0 && b.headphoneRight >= 0 && b.headphoneLeft < connected() && b.headphoneRight < connected() && b.headphoneLeft != b.headphoneRight; }
    bool pair (int left, int right) { return xtc::applyHeadphoneOutputs (state, topology, left, right, true).isEmpty(); }
    // The same steps as PlaybackOutputController::setLayout.
    juce::String layout (const std::vector<juce::String>& positions, int subs, int tr)
    {
        auto next = state; xtc::alignOutputs (next, topology, true);
        for (size_t i = 0; i < next.layout.outputChannels.size(); ++i)
        {
            const auto name = i < positions.size() ? positions[i] : juce::String ("None"); auto& o = next.layout.outputChannels[i];
            o.speakerPosition = name; o.role = name == "None" ? xtc::OutputRole::none : name == "TR" ? xtc::OutputRole::tr : name.startsWith ("SUB") ? xtc::OutputRole::lfe : xtc::OutputRole::speaker;
        }
        for (auto& b : next.banks) b.legacyBindings = false;
        auto& bank = next.active(); bank.includeSubs = subs > 0; bank.includeTr = tr > 0; bank.includedSubCount = subs; bank.includedTrCount = tr;
        bank.configured = bank.correctionReviewed = true; bank.topology = topology;
        const auto why = xtc::playbackOutputSetupError (next, connected(), topology, false);
        if (why.isEmpty()) { xtc::limitOptionalCounts (next); state = std::move (next); }
        return why;
    }
};
void pageChoices()
{
    int held = 0, off = 0, ahead = 0, refused = 0, fewPorts = 0, afterLayout = 0;
    for (int seed = 1; seed <= 1500; ++seed)
    {
        juce::Random random (seed); const int ports = 3 + random.nextInt (7);
        Pages pages; pages.topology = randomDevice (random, ports, true);
        const auto first = xtc::outputDevicePorts (pages.topology);
        pages.state = randomOutputs (random, first, std::max (first.size(), random.nextInt (ports + 2)));
        for (auto& b : pages.state.banks) b.topology = random.nextInt (4) ? pages.topology : randomDevice (random, ports, true);
        pages.state.banks[1].headphoneLeft = random.nextInt (first.size() + 1) - 1; pages.state.banks[1].headphoneRight = random.nextInt (first.size() + 1) - 1;
        // Earlier versions could save a count without outputs.
        if (random.nextInt (5) == 0) { pages.state.banks[1].includeSubs = true; pages.state.banks[1].includedSubCount = 1 + random.nextInt (4); }
        for (int step = 0; step < 10; ++step)
        {
            const auto where = "Seed " + std::to_string (seed) + " step " + std::to_string (step) + ": ";
            if (step) pages.topology = randomDevice (random, ports, true);
            const int n = pages.connected();
            pages.state.selected = xtc::PlaybackOutputType::headphones;
            if (n >= 2)
            {
                held += pages.error().isNotEmpty(); int choices = 0;
                for (int l = 0; l < n; ++l) for (int r = 0; r < n; ++r) if (l != r)
                {
                    auto before = pages.state; xtc::adoptOutputPorts (before, pages.topology, true);
                    const auto change = xtc::headphoneOptionals (before, xtc::orderOutputs (before, pages.topology), l, r);
                    auto p = pages; const bool applied = p.pair (l, r);
                    // The page never enables its button for a pair that the controller refuses. It also
                    // refuses the port of a used TR that another TR would replace when it returns.
                    check (applied || change.overlaps, where + "the page and the controller disagree");
                    if (change.overlaps) { ++refused; continue; }
                    ++choices; off += ! change.off.empty(); ahead += ! change.ahead.empty();
                    // Round 3: every reason that the page gives is true, and there is always one.
                    check (change.off.empty() == (change.ahead.empty() && ! change.blocked), where + "no reason, or one too many");
                    if (! change.blocked) for (const int i : change.off) check (i < n && i != l && i != r, where + "an output in the way is not mentioned");
                    for (const int i : change.ahead)
                        check (i < n && ! xtc::playbackOptionalUsed (before, xtc::PlaybackOutputType::headphones, xtc::orderOutputs (before, pages.topology).source[(size_t) i])
                               && std::any_of (change.off.begin(), change.off.end(), [&] (int o) { return o > i && o < n && o != l && o != r; }), where + "blames an output that is not ahead");
                    check (p.error().isEmpty(), where + "the pair does not end the hold: " + p.error().toStdString());
                    check (p.state.banks[0].includedSubCount == pages.state.banks[0].includedSubCount && p.state.banks[0].includedTrCount == pages.state.banks[0].includedTrCount, where + "the speakers lost a SUB or TR");
                    int played = 0;
                    for (int i = 0; i < (int) p.state.layout.outputChannels.size(); ++i) if (xtc::playbackOptionalUsed (p.state, xtc::PlaybackOutputType::headphones, i))
                    {
                        ++played; check (i < n && i != l && i != r, where + "a SUB or TR without its own output plays");
                        const auto order = xtc::orderOutputs (before, pages.topology);
                        check (xtc::playbackOptionalUsed (before, xtc::PlaybackOutputType::headphones, order.source[(size_t) i]), where + "a SUB or TR plays that was never chosen");
                    }
                    int chosen = 0; for (int i = 0; i < (int) before.layout.outputChannels.size(); ++i) chosen += xtc::playbackOptionalUsed (before, xtc::PlaybackOutputType::headphones, i);
                    checkNear (played + (int) change.off.size(), chosen, 0, where + "an output stops without being named");
                }
                check (choices > 0, where + "the page of the headphones offers nothing");
            }
            else ++fewPorts;
            // The layout page never waits for the ears, and leaves nothing that the other page cannot finish.
            {
                auto p = pages; const auto why = p.layout ({}, 0, 0); check (why.isEmpty(), where + "the layout page refuses: " + why.toStdString());
                if (p.ears()) check (p.error().isEmpty(), where + "the layout does not end the hold: " + p.error().toStdString());
                else if (n >= 2) { ++afterLayout; check (p.pair (0, 1) && p.error().isEmpty(), where + "nothing ends the hold after the layout"); }
            }
            {
                auto p = pages; p.state.selected = xtc::PlaybackOutputType::speakers;
                const auto why = p.layout ({ "FL" }, 0, 0); check (why.isEmpty() && p.error().isEmpty(), where + "speakers: " + (why + p.error()).toStdString());
                p.state.selected = xtc::PlaybackOutputType::headphones;
                if (n >= 2) check (p.pair (n - 1, 0) && p.error().isEmpty(), where + "headphones after the speakers");
            }
            // Go on from any choice of either page, also one that puts a SUB on an ear.
            if (random.nextBool()) pages.state.selected = xtc::PlaybackOutputType::speakers;
            if (n >= 2 && random.nextInt (3) == 0) pages.pair (random.nextInt (n), random.nextInt (n));
            else if (random.nextInt (3) == 0)
            {
                // Only the counts change. A SUB whose channel is gone stays assigned and can return.
                auto next = pages.state; xtc::alignOutputs (next, pages.topology, true); std::vector<juce::String> positions; int subs = 0, tr = 0;
                for (const auto& o : next.layout.outputChannels) { positions.push_back (o.role == xtc::OutputRole::none ? juce::String ("None") : o.speakerPosition); if ((int) positions.size() <= n) { subs += o.role == xtc::OutputRole::lfe; tr += o.role == xtc::OutputRole::tr; } }
                pages.layout (positions, random.nextInt (subs + 1), random.nextInt (tr + 1));
            }
            else if (random.nextInt (3))
            {
                std::vector<juce::String> positions; int subs = 0, tr = 0, speakers = 0;
                for (int i = 0; i < n; ++i) switch (random.nextInt (5)) { case 0: positions.push_back ("SUB" + juce::String (++subs)); break; case 1: positions.push_back ("TR"); ++tr; break;
                    case 2: case 3: positions.push_back ("SPK" + juce::String (++speakers)); break; default: positions.push_back ("None"); }
                pages.layout (positions, random.nextInt (subs + 1), random.nextInt (tr + 1));
            }
            for (const auto& b : pages.state.banks)
                check (b.topology.isEmpty() || pages.state.ports.empty() || xtc::port_order::names (pages.state.ports, xtc::outputDevicePorts (b.topology)), where + "a confirmation refers to another order");
        }
    }
    check (held > 3000 && off > 1000 && ahead >= 10 && refused > 500 && fewPorts > 100 && afterLayout > 500, "Too few cases: " + std::to_string (held) + " " + std::to_string (off) + " " + std::to_string (ahead) + " " + std::to_string (refused) + " " + std::to_string (fewPorts) + " " + std::to_string (afterLayout));
}

// Round 2, finding 3: the rows of a correction file by role, for files with and without ports.
void correctionRowsModel()
{
    using Rows = std::vector<xtc::OutputChannelConfig>;
    const auto played = [] (const Rows& rows, size_t i, bool phones)
    { const auto role = rows[i].role; return role != xtc::OutputRole::none && (! phones || role == xtc::OutputRole::headphone || role == xtc::OutputRole::lfe || role == xtc::OutputRole::tr); };
    int exact = 0, refused = 0, skipped = 0;
    for (int seed = 1; seed <= 2000; ++seed)
    {
        juce::Random random (seed); const auto where = "Seed " + std::to_string (seed) + ": "; const int ports = 3 + random.nextInt (6);
        std::vector<int> every; for (int i = 0; i < ports; ++i) every.push_back (i);
        const auto all = deviceList ("Main", every), now = randomDevice (random, ports, false);
        auto state = randomOutputs (random, xtc::outputDevicePorts (all), ports);
        state.banks[1].headphoneLeft = random.nextInt (ports); state.banks[1].headphoneRight = (state.banks[1].headphoneLeft + 1 + random.nextInt (ports - 1)) % ports;
        state.banks[0].topology = state.banks[1].topology = all; xtc::adoptOutputPorts (state, all, true);
        const auto type = random.nextBool() ? xtc::PlaybackOutputType::headphones : xtc::PlaybackOutputType::speakers; const bool phones = type == xtc::PlaybackOutputType::headphones;
        const auto file = xtc::correctionOutputs (state, type); const auto filePorts = state.ports;
        std::vector<bool> used; for (int i = 0; i < ports; ++i) used.push_back (xtc::playbackRowUsed (state, type, i));
        xtc::alignOutputs (state, now, true);
        const auto current = xtc::correctionOutputs (state, type); std::vector<bool> connected;
        const int n = xtc::outputDevicePorts (now).size(); for (size_t i = 0; i < current.size(); ++i) connected.push_back ((int) i < n);
        const auto rows = xtc::matchCorrection (file, filePorts, current, state.ports, connected, type);
        check (rows.open.empty(), where + "the project does not know its own file");
        for (size_t i = 0; i < current.size(); ++i)
        {
            if (! played (current, i, phones)) { check (rows.from[i] < 0, where + "an unused row receives a correction"); continue; }
            check (rows.from[i] >= 0 && filePorts[(size_t) rows.from[i]] == state.ports[i], where + "a correction is on another port"); ++exact;
        }
        // Another computer: other channels, the same roles in the same order, no ports in common.
        std::vector<juce::StringArray> foreign; for (int i = 0; i < ports; ++i) foreign.push_back (juce::StringArray ("Fake|Elsewhere|" + juce::String (i)));
        const auto moved = xtc::matchCorrection (file, foreign, file, filePorts, std::vector<bool> (file.size(), true), type);
        for (size_t i = 0; i < file.size(); ++i) check (! played (file, i, phones) || moved.from[i] == (int) i, where + "another device");
        // One corrected output is not assigned here.
        const auto gone = (size_t) random.nextInt (ports); if (! played (file, gone, phones)) continue;
        auto fewer = file; fewer[gone].role = xtc::OutputRole::none; fewer[gone].speakerPosition.clear();
        for (const bool known : { true, false })
        {
            const auto less = xtc::matchCorrection (file, known ? filePorts : std::vector<juce::StringArray>{}, fewer, filePorts, std::vector<bool> (file.size(), true), type, used);
            // Round 3: a SUB or TR that the headphones did not play is named, everything else refuses the file.
            const bool needed = used[gone] || ! phones; const auto& names = needed ? less.open : less.skipped; ++(needed ? refused : skipped);
            check (! names.empty(), where + "a corrected output disappeared without a word");
            if (known) check (names.size() == 1 && (names[0] == (int) gone || names[0] < 0) && (needed ? less.skipped : less.open).empty(), where + "names another output");
            if (needed) continue;
            for (size_t i = 0; i < file.size(); ++i) check (less.from[i] < 0 || (fewer[i].role == file[(size_t) less.from[i]].role && fewer[i].speakerPosition == file[(size_t) less.from[i]].speakerPosition), where + "a correction went to another output");
            if (known) for (size_t i = 0; i < file.size(); ++i) check (! played (fewer, i, phones) || less.from[i] == (int) i, where + "an output lost its correction");
            // Files of older versions do not say what was played.
            if (known) check (xtc::matchCorrection (file, filePorts, fewer, filePorts, std::vector<bool> (file.size(), true), type).open.empty(), where + "an older file is refused");
        }
        auto flat = file; flat[gone].dsp = {}; check (xtc::matchCorrection (flat, filePorts, fewer, filePorts, std::vector<bool> (file.size(), true), type).open.empty(), where + "a flat output is missed");
    }
    check (exact > 3000 && refused > 1000 && skipped > 60, "Too few cases: " + std::to_string (skipped));

    // Version a37cfa9 left the ears unmarked, and an earlier pair kept its feed.
    const auto plain = [] (int rows) { return Rows ((size_t) rows, [] { xtc::OutputChannelConfig o; o.role = xtc::OutputRole::none; return o; }()); };
    const auto left = xtc::OutputSourceSelect::programBusLeft, right = xtc::OutputSourceSelect::programBusRight;
    const auto now = [&] (int l, int r) { auto rows = plain (8); rows[(size_t) l].role = rows[(size_t) r].role = xtc::OutputRole::headphone; rows[(size_t) l].speakerPosition = "HPL"; rows[(size_t) r].speakerPosition = "HPR"; return rows; };
    const auto match = [&] (const Rows& file, const Rows& target) { return xtc::matchCorrection (file, {}, target, {}, std::vector<bool> (8, true), xtc::PlaybackOutputType::headphones); };
    auto file = plain (8); file[4].source = left; file[5].source = right; file[4].dsp.gainDb = -4; file[5].dsp.gainDb = -5; file[5].role = xtc::OutputRole::speaker; file[5].speakerPosition = "FL";
    auto rows = match (file, now (3, 4)); check (rows.open.empty() && rows.from[3] == 4 && rows.from[4] == 5, "Old ears after a shift");
    file[1].source = left; rows = match (file, now (4, 5)); check (rows.open.empty() && rows.skipped.empty() && rows.from[4] == 4 && rows.from[5] == 5, "An earlier pair without a correction");
    // The mirror image, an earlier pair with the only correction, looks the same. So neither is taken on other rows.
    rows = match (file, now (3, 4)); check (rows.open == std::vector<int> { -1 } && rows.from[3] < 0, "The only corrected left ear was guessed");
    file[1].dsp.gainDb = -1; rows = match (file, now (4, 5)); check (rows.open.empty() && rows.from[4] == 4 && rows.from[5] == 5 && rows.skipped == std::vector<int> { -1 }, "Two corrected left ears, the pair is where it was");
    rows = match (file, now (3, 4)); check (rows.open == std::vector<int> { -1 }, "A left ear was guessed");
    // Round 3: the ears moved from 1/2 to 5/6, where they have no correction.
    file = plain (8); file[0].source = file[4].source = left; file[1].source = file[5].source = right; file[0].dsp.gainDb = -9; file[1].dsp.gainDb = -8;
    rows = match (file, now (4, 5)); check (rows.open.empty() && rows.from[4] == 4 && rows.from[5] == 5 && rows.skipped == std::vector<int> { -1, -2 }, "Flat ears receive the correction of an earlier pair");
    check (match (file, now (3, 4)).open == std::vector<int> { -1, -2 }, "The correction of an earlier pair was guessed");
    file[4].role = file[5].role = xtc::OutputRole::headphone; file[4].speakerPosition = "HPL"; file[5].speakerPosition = "HPR";
    rows = match (file, now (2, 3)); check (rows.open.empty() && rows.skipped.empty() && rows.from[2] == 4 && rows.from[3] == 5, "Marked ears are certain");
    file = plain (8); file[4].dsp.gainDb = -4; check (match (file, now (4, 5)).open.size() == 2, "Corrections without any ear were ignored");
    check (match (plain (8), now (4, 5)).open.empty(), "A flat file is refused");
}

// Which renderer modes number the source of a custom route by output.
void routeSourceByMode()
{
    xtc::RoutingState routing; routing.outputChannels.resize (4);
    const char* names[] { "", "FL", "FR", "" };
    for (int i = 0; i < 4; ++i)
    { routing.outputChannels[(size_t) i].role = *names[i] ? xtc::OutputRole::speaker : i ? xtc::OutputRole::custom : xtc::OutputRole::none; routing.outputChannels[(size_t) i].speakerPosition = names[i]; }
    for (const auto mode : { xtc::spatial::RendererMode::legacy, xtc::spatial::RendererMode::direct, xtc::spatial::RendererMode::spatial, xtc::spatial::RendererMode::xtcOnly })
    {
        xtc::spatial::SpatialConfiguration c; c.rendererMode = mode; c.destination = xtc::spatial::RenderDestination::speakers;
        const auto lanes = xtc::spatial::activeRendererOutputLanes (c, &routing);
        check ((lanes == std::vector<int> { 1, 2 }) == xtc::customRouteStartsAtOutput (mode), "Mode " + std::to_string ((int) mode));
        auto state = emptyOutputs (4);
        state.ports = { { "Fake|Eight|0" }, { "Fake|Eight|1" }, { "Fake|Eight|2" }, { "Fake|Eight|3" } };
        state.banks[0].customRoutes = { { 1, 3, 1.0f } };
        xtc::alignOutputs (state, deviceList ("Eight", { 1, 2, 3 }), xtc::customRouteStartsAtOutput (mode));
        checkNear (state.banks[0].customRoutes[0].input, mode == xtc::spatial::RendererMode::legacy ? 1 : 0, 0, "Source in mode " + std::to_string ((int) mode));
        checkNear (state.banks[0].customRoutes[0].output, 2, 0, "Destination");
    }
}

const Suite suite { "routing", {
    { "link-group-move", joinsChosenHostAfterItsOldGroupDisappears },
    { "eq-numbers", readsEqNumbersStrictly },
    { "eq-text-round-trip", eqTextRoundTripsExactly },
    { "rew-notes", rewNotesStayText },
    { "rew-filter-metadata", rewFilterMetadata },
    { "rew-preamp", rewPreamp },
    { "rew-commands", rewCommandsStayRefused },
    { "port-model", portModel },
    { "port-replacement", portReplacement },
    { "wide-headphone-device", wideHeadphoneDevice },
    { "wide-document-port-order", wideDocumentPortOrder },
    { "ports-in-projects", portsInProjects },
    { "route-source-by-mode", routeSourceByMode },
    { "old-lists-model", oldListsModel },
    { "page-choices", pageChoices },
    { "correction-rows", correctionRowsModel }
} };
}
