// SPDX-License-Identifier: AGPL-3.0-only
#include "Mimo/MimoAuthoring.h"
#include "MimoTestWav.h"
#include "Persistence/LowbandMimoSerializer.h"
#include "Spatialization/SourceOrirMimo.h"
#include <juce_cryptography/juce_cryptography.h>
#include <chrono>
#include <complex>
#include <thread>

namespace
{
using namespace xtc;
using juce::File;
using juce::String;
using juce::var;
void expect (bool condition, const String& what)
{
    if (!condition) throw std::runtime_error (what.toStdString());
}
var object() { return var (new juce::DynamicObject()); }
void set (var& v, const char* name, var value) { v.getDynamicObject()->setProperty (name, value); }

mimo::DesignJob::Status run (const var& recipe, const File& root, bool cancel = false)
{
    mimo::DesignJob job;
    job.start (recipe, root.getChildFile ("no-python-or-tools-here"), root.getChildFile ("jobs"));
    if (cancel) job.cancel();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds (150);
    while (job.status().running && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for (std::chrono::milliseconds (10));
    auto status = job.status();
    expect (!status.running, "Native design timed out.");
    return status;
}

// Train on a 300 Hz mode and shift it to 330 Hz only at the held-out seat.
double roomSample (int offset, int seat, int speaker, bool mid)
{
    if (offset == 0) return 1 + .05*speaker + .02*seat;
    if (offset < 16) return 0;
    const double t = double (offset-16) / 48000;
    const double angle = 2*juce::MathConstants<double>::pi*t;
    const double bass = (speaker ? -.0025 : .003)*(1+.07*seat)*std::exp (-t/.07)
                      * std::sin (2*juce::MathConstants<double>::pi*65*t);
    return mid ? bass + .004*std::exp (-t/.009)*std::cos (angle*(seat == 3 ? 330 : 300)) : bass;
}

// Equivalent to the synthetic reference in test_generator.py. No recording,
// embedded runtime or external executable is required by this test.
var fixture (const File& root, bool source, bool fir, bool capture = false, bool mid = false)
{
    auto recipe = mimo::emptyRecipe (source);
    set (recipe, "reference_confirmed", true);
    auto m = recipe["measurement"];
    const auto settings = juce::JSON::parse (R"({"fir_basis_count":16,"fir_stride":96,
        "iir_sections":6,"iterations":800,"regularization":0.02,"direct_iir_sections":6,"direct_fir_taps":1024})");
    auto options = settings.clone();
    set (options, "backend", fir ? "fir" : "iir");
    if (fir)
    {
        // Exercise the actual 256-sample convolver partition plus 464 baked samples.
        set (options, "reference_delay_ms", 464.0 / 48);
        set (options, "new_runtime_latency_ms", 256.0 / 48);
    }
    set (m, "settings", options);
    for (int i = 0; i < 2; ++i)
    {
        auto s = object();
        set (s, "id", i ? "R" : "L");
        set (s, "enabled", true);
        set (s, "as_input", true);
        set (s, "low_hz", 15);
        set (s, "high_hz", 22000);
        m["speakers"].getArray()->add (s);
    }
    for (int p = 0; p < (source ? 1 : 4); ++p)
    {
        auto pos = object();
        const String id = "p" + String (p);
        set (pos, "id", id);
        set (pos, "enabled", true);
        set (pos, "timing_eligible", true);
        set (pos, "split", p == 3 ? "holdout" : "train");
        set (pos, "weight", 1);
        m["positions"].getArray()->add (pos);
        juce::MemoryOutputStream wav;
        const int frame = capture ? 8 : 16, size = 12288*frame;
        wav.write ("RIFF", 4); wav.writeInt (36+size); wav.write ("WAVEfmt ", 8); wav.writeInt (16);
        wav.writeShort (3); wav.writeShort (2); wav.writeInt (48000); wav.writeInt (48000*frame);
        wav.writeShort (frame); wav.writeShort (4*frame); wav.write ("data", 4); wav.writeInt (size);
        for (int n = 0; n < 12288; ++n)
            for (int i = 0; i < 2; ++i)
            {
                // Allow the source importer to estimate noise before the direct arrival.
                const int at = (capture ? 1200 : 96)+p*8+i*24;
                // A single Dirac spike is not a sustained binaural onset.
                constexpr double direct[] { .04, .12, .5, 1, .45, -.08, -.34, -.3, -.16, -.09, .02, .06 };
                const int offset = n-at+3;
                const double sample = capture && offset >= 0 && offset < 12 ? .7*direct[offset] :
                                      roomSample (n-at, p, i, mid);
                if (capture) wav.writeFloat (float (sample));
                else wav.writeDouble (sample);
            }
        const auto file = root.getChildFile (id+".wav");
        expect (file.replaceWithData (wav.getData(), wav.getDataSize()), "Cannot write fixture.");
        const auto hash = juce::SHA256 (file).toHexString();
        for (int i = 0; i < 2; ++i)
        {
            auto cell = object();
            set (cell, "position", id);
            set (cell, "speaker", i ? "R" : "L");
            set (cell, "path", file.getFullPathName());
            set (cell, "sha256", hash);
            set (cell, "channel", i);
            set (cell, "crop_start_sample", 0);
            set (cell, "arrival_sample", 96+p*8+i*24);
            set (cell, "direct_end_sample", 192+p*8+i*24);
            if (source)
            {
                set (cell, "original_path", file.getFullPathName());
                set (cell, "original_sha256", hash);
                set (cell, "original_channel", i);
                set (cell, "common_padding_samples", 0);
            }
            m["measurements"].getArray()->add (cell);
        }
    }
    return recipe;
}

void checkResult (const mimo::DesignJob::Status& status, bool source, bool fir, bool mid = false)
{
    const auto& review = status.review;
    expect (status.complete && bool (review["coefficients_reloaded"]), status.detail);
    expect (bool (review["eligible"]), "Known good filter rejected.");
    std::fprintf (stdout, "%s %s %s\n", source ? "source" : "physical", fir ? "FIR" : "IIR",
                  juce::JSON::toString (review["gates"], true).toRawUTF8());
    expect (review["curves"].isArray() && review["curves"].getArray()->size() == (source ? 2 : 8), "Missing review curves.");
    const File file (review["artifact"].toString());
    expect (juce::SHA256 (file).toHexString() == review["sha256"].toString(), "MIMO checksum mismatch.");
    String error;
    std::shared_ptr<const LowbandMimoArtifact> a;
    expect (loadLowbandMimoArtifact (file, a, error), error);
    expect (a->sourceOnly == source && a->timingQualified && a->inputIds == std::vector<std::string> {"L", "R"}
            && (a->backend == LowbandMimoArtifact::Backend::fir) == fir, "MIMO identity changed.");
    LowbandMimoCorrection processor;
    LowbandMimoCorrection::Binding binding;
    binding.inputIds = a->inputIds;
    binding.outputIds = a->outputIds;
    std::string reason;
    const bool prepared = processor.prepare (a, 48000, 128, binding, reason);
    expect (prepared == (!source && bool (review["eligible"])), "Physical admission mismatch: " + String (reason));
    if (prepared)
    {
        std::printf ("worst magnitude=%g dB phase=%g deg row=%g dB\n",
                     double(review["magnitude_rms_db"]), double(review["phase_rms_deg"]), double(review["maximum_row_gain_db"]));
        if (!mid && fir && juce::SystemStats::getEnvironmentVariable ("SPARC_MIMO_RENDER", {}) == "1")
        {
            processor.reset();
            juce::Random random (2312);
            juce::AudioBuffer<float> audio (2, 96000);
            float l[128], r[128];
            const float* ins[] {l,r};
            for (int t=0; t<audio.getNumSamples(); t+=128)
            {
                for (int k=0; k<128; ++k)
                {
                    l[k]=.16f*(random.nextFloat()-.5f)+.05f*float(std::sin(2*juce::MathConstants<double>::pi*65*(t+k)/48000));
                    r[k]=.16f*(random.nextFloat()-.5f);
                }
                float* outs[] {audio.getWritePointer(0,t), audio.getWritePointer(1,t)};
                expect (processor.process (ins, 2, outs, 2, 128), "Native WAV render failed.");
            }
            xtc::test::writeMimoWav (audio, "native.wav");
        }
        for (int input=0; input<2; ++input)
        {
            processor.reset();
            float l[128] {}, r[128] {}, ol[128] {}, oright[128] {};
            const float* ins[] {l,r}; float* outs[] {ol,oright};
            (input ? r : l)[0]=1;
            std::array<std::array<float,8192>,2> impulse {};
            double power=0, beforePeak=0, peak=0;
            for (int block=0; block<64; ++block)
            {
                expect (processor.process (ins, 2, outs, 2, 128), "Failed physical MIMO process.");
                l[0]=r[0]=0;
                for (int n=0; n<128; ++n)
                {
                    for (int ch=0; ch<2; ++ch) impulse[ch][128*block+n]=outs[ch][n];
                    const double v=outs[a->primaryOutputs[input]][n];
                    if (std::abs(v)>peak)
                    {
                        beforePeak=power;
                        peak=std::abs(v);
                    }
                    power+=v*v;
                }
            }
            expect (std::isfinite(power) && power>0, "No physical MIMO impulse.");
            const double preDb=10*std::log10(std::max(1.e-30,beforePeak/(peak*peak)));
            std::printf ("physical %s primary %d pre-peak energy/peak^2 = %.3f dB\n",
                         fir ? "FIR" : "IIR", input, preDb);
            if (mid)
            {
                using C = std::complex<double>;
                double energy = 0, dip = 0;
                for (int hz=120; hz<=700; hz+=5)
                {
                    const auto z = std::polar (1., -2*juce::MathConstants<double>::pi*hz/48000);
                    C total {};
                    for (int ch=0; ch<2; ++ch)
                    {
                        C filter {}, room {};
                        for (int n=8191; n>=0; --n) filter = filter*z + double (impulse[ch][n]);
                        for (int n=12287; n>=0; --n)
                        {
                            room = room*z + roomSample (n-120-ch*24, 3, ch, true);
                        }
                        total+=room*filter;
                    }
                    // Mean direct amplitude of the six training paths.
                    const double db=20*std::log10(std::abs(total)/1.045);
                    energy+=db*db;
                    dip=std::min(dip,db);
                }
                std::printf ("mid rms=%g dip=%g\n",std::sqrt(energy/117),dip);
                expect (std::sqrt (energy/117) < (input ? 1.35 : 1.27) && dip > -1.268,
                        "Shifted midband resonance regression.");
            }
            expect (preDb <= -40., "Excess primary pre-ringing.");
        }
    }
    if (source && bool (review["eligible"]))
    {
        std::vector<spatial::StereoBrir> brir (2);
        for (int i = 0; i < 2; ++i)
        {
            brir[i].direction.id = i ? "R" : "L";
            brir[i].ears[0] = { 1.f };
            brir[i].ears[1] = { 1.f };
            brir[i].omnidirectionalImpulse = { 1.f };
        }
        const auto selected = spatial::sourceOrirMimoFromArtifact (brir, *a);
        expect (bool (selected), "Source admission: " + selected.error);
    }
}
}

void checkNativeMimo (const char* comparisonFile)
{
    if (comparisonFile)
    {
        const File request (String::fromUTF8 (comparisonFile));
        const auto status = run (juce::JSON::parse (request), request.getParentDirectory());
        expect (status.complete, status.detail);
        std::printf ("%s\n", status.directory.getFileName().toRawUTF8());
        return;
    }
    const auto root = File::getSpecialLocation (File::tempDirectory).getChildFile (juce::Uuid().toString());
    expect (!root.exists() && root.createDirectory().wasOk(), "Cannot create isolated test root.");
    struct Guard { File dir; ~Guard() { dir.deleteRecursively(); } } guard {root};
    auto shifted = fixture (root, false, true, false, true);
    checkResult (run (shifted, root), false, true, true);
    for (bool source : {false, true})
        for (bool fir : {true, false})
        {
            auto request = fixture (root, source, fir);
            auto status = run (request, root);
            checkResult (status, source, fir);
        }
    // Exercise the actual BRIR/ORIR import path, including a digital reference
    // with non-zero shifts and no manual timing declaration.
    auto automatic = fixture (root, true, true, true);
    spatial::SpatialConfiguration config;
    for (int i = 0; i < 2; ++i)
    {
        spatial::BrirAssignment assignment;
        assignment.channelId = i == 0 ? "FL" : "FR";
        assignment.stereoFile = assignment.omniFile = root.getChildFile ("p0.wav").getFullPathName();
        assignment.omniChannel = i;
        config.virtualBrirs.push_back (assignment);
    }
    auto captured = mimo::captureSource (config, root.getChildFile ("snapshot"));
    expect (bool (captured), captured.error);
    set (captured.measurement, "settings", automatic["measurement"]["settings"]);
    set (automatic, "measurement", captured.measurement);
    set (automatic, "reference_confirmed", false);
    expect (mimo::hasAutomaticSourceReference (automatic), "Lost automatic timing reference.");
    const auto generated = run (automatic, root);
    expect (generated.complete && bool (generated.review["eligible"]), generated.detail);
    expect (root.getChildFile ("p0.wav").appendText ("changed"), "Cannot mutate test source.");
    expect (!run (automatic, root).complete, "Accepted modified original BRIR and ORIR.");
    std::puts ("Automatic BRIR/ORIR timing and stale source rejection passed.");
    auto recipe = fixture (root, false, true);
    expect (run (recipe, root, true).cancelled, "Cancellation lost.");
    {
        auto controlled = recipe.clone();
        auto plant = controlled["measurement"];
        auto config = plant["settings"];
        set (config, "support_high_hz", 150.);
        auto groups = juce::JSON::parse (R"([{"id":"L","enabled":false,"low":20,"high":145,"gain":-8},
                                             {"id":"R","enabled":true,"low":20,"high":140,"gain":-12}])");
        set (plant, "support_groups", groups);
        expect (mimo::validRecipe (controlled), "Support groups rejected.");
        auto generated = run (controlled, root);
        expect (generated.complete && bool (generated.review["coefficients_reloaded"]), generated.detail);
        expect (double (generated.review["settings"]["support_high_hz"]) == 150., "Fsiso lost.");
        String reason;
        std::shared_ptr<const LowbandMimoArtifact> artifact;
        expect (loadLowbandMimoArtifact (File (generated.review["artifact"].toString()), artifact, reason), reason);
        expect (artifact->firLength > 0 && artifact->fir.size() == size_t (4 * artifact->firLength), "Missing 2x2 FIR.");
        for (int i=0; i<artifact->firLength; ++i)
            expect (artifact->fir[size_t (artifact->firLength+i)] == 0.f, "Disabled L support leaked.");
        expect (std::abs (lowbandMimoResponse (*artifact, 0, 0, 1000.)) > 0.01, "Disabled the primary path.");
        expect (std::abs (lowbandMimoResponse (*artifact, 1, 0, 70.)) < 0.26, "Support exceeds -12 dB.");
        auto bad = groups.getArray()->getReference(0);
        set (bad, "high", 19);
        expect (!mimo::validRecipe (controlled), "Inverted support range accepted.");
    }
    auto changed = recipe.clone();
    auto measurement = changed["measurement"];
    set (measurement, "timing_reference", "paired_virtual_alignment");
    expect (!run (changed, root).complete, "Virtual timing used as physical timing.");
    changed = recipe.clone();
    set (changed, "reference_confirmed", "false");
    expect (!run (changed, root).complete, "Non-boolean timing confirmation accepted.");
    changed = recipe.clone();
    auto settings = changed["measurement"]["settings"];
    set (settings, "reference_delay_ms", 10.);
    set (settings, "new_runtime_latency_ms", 5.);
    auto offline = run (changed, root);
    expect (offline.complete && bool (offline.review["eligible"]), offline.detail);
    std::shared_ptr<const LowbandMimoArtifact> a;
    String error;
    expect (loadLowbandMimoArtifact (File (offline.review["artifact"].toString()), a, error), error);
    LowbandMimoCorrection processor;
    LowbandMimoCorrection::Binding binding;
    binding.inputIds = a->inputIds;
    binding.outputIds = a->outputIds;
    std::string reason;
    expect (!processor.prepare (a, 48000, 128, binding, reason), "240 samples cannot fit a 256-sample partition.");
    changed = recipe.clone();
    settings = changed["measurement"]["settings"];
    set (settings, "iterations", 1);
    auto failed = run (changed, root);
    expect (failed.complete && !bool (failed.review["eligible"]), "Nonconverged filter accepted.");
    changed = recipe.clone();
    changed["measurement"]["measurements"].getArray()->remove (0);
    expect (!run (changed, root).complete, "Missing measurement accepted.");
    changed = recipe.clone();
    set (changed["measurement"]["measurements"].getArray()->getReference (0), "sha256", String::repeatedString ("0", 64));
    expect (!run (changed, root).complete, "Stale hash accepted.");
}
