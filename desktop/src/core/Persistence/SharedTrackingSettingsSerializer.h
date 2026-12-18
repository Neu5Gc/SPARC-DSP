#pragma once
#include "Xtc/SharedDummyHead/SharedTrackingModel.h"

namespace xtc::persistence
{
inline juce::var serialiseSharedTrackingSettings(shared_dummy_head::TrackingSettings settings)
{
    settings.sanitise();
    auto* object = new juce::DynamicObject();
    object->setProperty ("acousticModel", settings.acousticModel);
    object->setProperty ("speakerDistanceCm", settings.speakerDistanceCm);
    object->setProperty ("hrtfElevationDegrees", settings.hrtfElevationDegrees);
    object->setProperty ("hrtfEarReference", settings.hrtfEarReference);
    object->setProperty ("templateTiming", settings.templateTiming);
    object->setProperty ("speakerHeightCm", settings.speakerHeightCm);
    object->setProperty ("earSpacingCm", settings.earSpacingCm);
    object->setProperty ("referenceEarSpacingCm", settings.referenceEarSpacingCm);
    object->setProperty ("speakerSpacingCm", settings.speakerSpacingCm);
    object->setProperty ("listeningDistanceCm", settings.listeningDistanceCm);
    object->setProperty ("lateralRangeCm", settings.lateralRangeCm);
    object->setProperty ("yawRangeDegrees", settings.yawRangeDegrees);
    object->setProperty ("motionAxis", settings.motionAxis);
    object->setProperty ("yawDirectionSign", settings.yawDirectionSign);
    object->setProperty ("webcamScaleMethod", settings.webcamScaleMethod);
    object->setProperty ("faceWidthOffsetCm", settings.faceWidthOffsetCm);
    object->setProperty ("noseToHeadCentreCm", settings.noseToHeadCentreCm);
    object->setProperty ("mirrorTrackingView", settings.mirrorTrackingView);
    object->setProperty ("lateralUnitsToCm", settings.lateralUnitsToCm);
    object->setProperty ("lateralCalibrationValid", settings.lateralCalibrationValid);
    object->setProperty ("lateralCalibrationSourceId", settings.lateralCalibrationSourceId);
    return juce::var (object);
}
inline shared_dummy_head::TrackingSettings deserialiseSharedTrackingSettings(const juce::var& value)
{
    shared_dummy_head::TrackingSettings settings;
    if (auto* object = value.getDynamicObject())
    {
        if (object->hasProperty ("acousticModel")) settings.acousticModel = (int) object->getProperty ("acousticModel");
        if (object->hasProperty ("speakerDistanceCm")) settings.speakerDistanceCm = (double) object->getProperty ("speakerDistanceCm");
        if (object->hasProperty ("hrtfElevationDegrees")) settings.hrtfElevationDegrees = (int) object->getProperty ("hrtfElevationDegrees");
        if (object->hasProperty ("hrtfEarReference")) settings.hrtfEarReference = (int) object->getProperty ("hrtfEarReference");
        if (object->hasProperty ("templateTiming")) settings.templateTiming = (int) object->getProperty ("templateTiming");
        if (object->hasProperty ("speakerHeightCm")) settings.speakerHeightCm = (double) object->getProperty ("speakerHeightCm");
        if (object->hasProperty ("earSpacingCm")) settings.earSpacingCm = (double) object->getProperty ("earSpacingCm");
        if (object->hasProperty ("referenceEarSpacingCm")) settings.referenceEarSpacingCm = (double) object->getProperty ("referenceEarSpacingCm");
        if (object->hasProperty ("speakerSpacingCm")) settings.speakerSpacingCm = (double) object->getProperty ("speakerSpacingCm");
        if (object->hasProperty ("listeningDistanceCm")) settings.listeningDistanceCm = (double) object->getProperty ("listeningDistanceCm");
        if (object->hasProperty ("lateralRangeCm")) settings.lateralRangeCm = (double) object->getProperty ("lateralRangeCm");
        if (object->hasProperty ("yawRangeDegrees")) settings.yawRangeDegrees = (double) object->getProperty ("yawRangeDegrees");
        if (object->hasProperty ("motionAxis")) settings.motionAxis = (int) object->getProperty ("motionAxis");
        if (object->hasProperty ("yawDirectionSign")) settings.yawDirectionSign = (int) object->getProperty ("yawDirectionSign");
        if (object->hasProperty ("lateralUnitsToCm")) settings.lateralUnitsToCm = (double) object->getProperty ("lateralUnitsToCm");
        if (object->hasProperty ("lateralCalibrationValid")) settings.lateralCalibrationValid = (bool) object->getProperty ("lateralCalibrationValid");
        if (object->hasProperty ("lateralCalibrationSourceId")) settings.lateralCalibrationSourceId = object->getProperty ("lateralCalibrationSourceId").toString();
        // A previously calibrated move remains authoritative on old saved states.
        settings.webcamScaleMethod = settings.lateralCalibrationValid ? 0 : 1;
        if (object->hasProperty ("webcamScaleMethod")) settings.webcamScaleMethod = (int) object->getProperty ("webcamScaleMethod");
        if (object->hasProperty ("faceWidthOffsetCm")) settings.faceWidthOffsetCm = (double) object->getProperty ("faceWidthOffsetCm");
        if (object->hasProperty ("noseToHeadCentreCm")) settings.noseToHeadCentreCm = (double) object->getProperty ("noseToHeadCentreCm");
        if (object->hasProperty ("mirrorTrackingView")) settings.mirrorTrackingView = (bool) object->getProperty ("mirrorTrackingView");
    }
    settings.sanitise();
    return settings;
}
} // namespace xtc::persistence
