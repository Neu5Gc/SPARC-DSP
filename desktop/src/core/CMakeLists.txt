include(GenerateExportHeader)

set(XTC_LIBMYSOFA_SOURCE_DIR ${CMAKE_SOURCE_DIR}/third_party/libmysofa_minimal/src)
set(XTC_LIBMYSOFA_ZLIB_INCLUDE_DIR "${JUCE_DIR}/modules/juce_core/zip/zlib")
file(GLOB zlib_sources CONFIGURE_DEPENDS "${XTC_LIBMYSOFA_ZLIB_INCLUDE_DIR}/*.c")
add_library(sparc_z STATIC ${zlib_sources})

set(XTC_LIBMYSOFA_ZLIB_LIBRARY sparc_z)
set(XTC_LIBMYSOFA_BINARY_DIR ${CMAKE_CURRENT_BINARY_DIR}/libmysofa_generated)

set(CPACK_PACKAGE_VERSION_MAJOR 1)
set(CPACK_PACKAGE_VERSION_MINOR 3)
set(CPACK_PACKAGE_VERSION_PATCH 3)
file(MAKE_DIRECTORY ${XTC_LIBMYSOFA_BINARY_DIR})
configure_file(${XTC_LIBMYSOFA_SOURCE_DIR}/config.h.in ${XTC_LIBMYSOFA_BINARY_DIR}/config.h)

set(XTC_LIBMYSOFA_SOURCES
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/reader.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hdf/superblock.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hdf/dataobject.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hdf/btree.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hdf/fractalhead.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hdf/gunzip.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hdf/gcol.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/check.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/spherical.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/lookup.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/tools.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/kdtree.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/neighbors.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/interpolate.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/resample.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/loudness.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/minphase.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/easy.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf/cache.c
    ${XTC_LIBMYSOFA_SOURCE_DIR}/resampler/speex_resampler.c
)

add_library(xtc_libmysofa STATIC ${XTC_LIBMYSOFA_SOURCES})

generate_export_header(xtc_libmysofa
    BASE_NAME MYSOFA
    EXPORT_FILE_NAME ${XTC_LIBMYSOFA_BINARY_DIR}/mysofa_export.h
    STATIC_DEFINE MYSOFA_STATIC
)

target_include_directories(xtc_libmysofa
    PUBLIC
        ${XTC_LIBMYSOFA_SOURCE_DIR}/hrtf
        ${XTC_LIBMYSOFA_BINARY_DIR}
    PRIVATE
        ${XTC_LIBMYSOFA_ZLIB_INCLUDE_DIR}
)

target_link_libraries(xtc_libmysofa
    PUBLIC
        ${XTC_LIBMYSOFA_ZLIB_LIBRARY}
)

juce_add_binary_data(sparc_response_data
    HEADER_NAME ResponseDefaultsData.h
    NAMESPACE SparcResponseData
    SOURCES
        ${CMAKE_SOURCE_DIR}/../assets/ResponseDefaults/Anechoic/default_anechoic.wav
        ${CMAKE_SOURCE_DIR}/../assets/ResponseDefaults/Bass/default_bass.wav
)

set(XTC_CORE_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/Mimo/MimoInputAdapters.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/SourceOrirMimo.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Processing/FdrpCentreDesign.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Processing/MonoCorrection.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/LearnedHrtfModel.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/LowbandMimoCorrection.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/LowbandMimoSerializer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Design/XtcFilterWavExport.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/ImpulseTailConditioning.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/EtcEnvelope.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/BandDistributedXtc.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/MultiSpeakerXtc.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/FiniteMultiSpeakerXtc.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/ConstrainedMultiSpeakerXtc.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/LayoutSweepSequence.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/HeadphoneRoomSimulation.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/BrirSourcePreparation.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/core/Spatialization/BrirPeakCorrespondence.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/BrirCorrespondenceAlignment.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/FilterLatency.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/PerceptualField.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/PerceptualRoom.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/EarlyTemporalTransport.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/TemporalEarlyAdapter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/DirectDecoderReference.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/SpatialPreparationAnalysis.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/ResponseDefaults.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/SpatialSharedHrtf.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/TrackedStereoXtc.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/ItdGeometryEstimate.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/ItdGeometryEstimate.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/TrackedStereoXtc.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/MimoConvolver.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/RetargetableBrirConvolver.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/ContinuousHrtfField.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/SphericalHrtfBank.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/TrackedBrirField.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/SpatialLayout.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/Scene.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/DirectionalField.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/DirectionalLateNetwork.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/SpatialPostEq.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Spatialization/FrontalHeadphoneReference.cpp
 Spatialization/SpatialSweepImport.cpp
 Measurements/BrirVoicing.cpp
 Spatialization/SpatialBrirVoicing.cpp
 Spatialization/BinauralBrirPreparation.cpp
 ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/core/Measurements/BinauralLowBandMimo.cpp
 ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/core/Measurements/BinauralMimoMetrics.cpp
 Spatialization/SpatialBrir.cpp
 Spatialization/SpatialBrirExport.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Generation/GeneratorMath.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Generation/GeneratorRenderer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Generation/ResearchGenerator.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/RoomCorrectionSystemDesign.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/RoomCorrectionStages.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/RoomCorrectionPrediction.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/SystemPresetSerializer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/CorrectionEq.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/CorrectionEq.h
    ${CMAKE_CURRENT_SOURCE_DIR}/HeadTracking/HeadTrackingTypes.h
    ${CMAKE_CURRENT_SOURCE_DIR}/HeadTracking/OpenSeeFacePacketParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/HeadTracking/OpenSeeFacePacketParser.h
    ${CMAKE_CURRENT_SOURCE_DIR}/HeadTracking/OpenTrackUdpParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/HeadTracking/OpenTrackUdpParser.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/core/HeadTracking/YawCellSelector.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/HeadTracking/YawCellSelector.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/AppStateStore.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/HeadphonePresetLibrary.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/AppStateStore.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/AppPaths.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/AppPaths.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/FormulaPresetSerializer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/FormulaPresetSerializer.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/XtcPresetSerializer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/XtcPresetSerializer.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/RoutingStateSerializer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/RoutingStateSerializer.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/SparcProjectSerializer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/SparcProjectSerializer.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/RoutingPresetSerializer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Persistence/RoutingPresetSerializer.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirConditioning.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirConditioning.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirData.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirProjectWav.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirData.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirInterpolation.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirInterpolation.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/HybridBrtfField.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/HybridBrtfField.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/HybridBrtfAlignmentPolicy.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/PersonalHrirProfile.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/PersonalHrirProfile.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/HeadTrackedBrirBundle.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/HeadTrackedBrirBundle.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirItdAlignment.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirItdAlignment.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirHeadModelItd.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirHeadModelItd.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Audio/AudioDeviceRecovery.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirSanityCheck.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirSanityCheck.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirPreviewPlotUtils.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Brir/BrirPreviewPlotUtils.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Dsp/FractionalDelay.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Dsp/FractionalDelay.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Capture/BrirMeasurementProcessor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Capture/BrirMeasurementProcessor.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Capture/MicCalibrationData.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Capture/MicCalibrationData.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/AcousticTimingAnalysis.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/AcousticTimingAnalysis.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/ImpulseWindow.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/ImpulseWindow.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/MeasurementSweepPolicy.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/MeasurementSweepPolicy.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/MicrophoneCalibrationProfile.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/MicrophoneCalibrationProfile.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/OmnidirectionalCorrectionDesigner.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/OmnidirectionalCorrectionDesigner.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/RoomCorrectionApplyRequest.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/RoomCorrectionApplyRequest.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/core/Measurements/RoomCorrectionTargetCurve.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/RoomCorrectionTargetCurve.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/RoomCorrectionWorkspace.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/RoomCorrectionWorkspace.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/MeasurementResultSet.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/MeasurementResultSet.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/MeasurementSetExporter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/MeasurementSetExporter.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/OmnidirectionalMeasurementPolicy.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Measurements/OmnidirectionalMeasurementPolicy.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/RoutingModel.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/RoutingModel.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/RoutingValidator.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/RoutingValidator.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/RoutingCompiler.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/RoutingCompiler.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/TrOutputProcessing.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/TrOutputProcessing.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/LinkGroupOperations.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/LinkGroupOperations.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/RoutingPresetOperations.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/RoutingPresetOperations.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/InputConvolutionOperations.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/InputConvolutionOperations.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/RewEqImport.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Routing/RewEqImport.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Design/BetaCurve.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Design/BetaCurve.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Design/FilterDesignTypes.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Design/FilterDesignTypes.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Adaptive/AdaptiveXtcTypes.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Adaptive/AdaptiveXtcTypes.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Adaptive/AdaptiveStaticFilterRenderer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Adaptive/AdaptiveStaticFilterRenderer.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/XtcModeIds.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/SharedDummyHead/SharedDummyHeadTypes.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/SharedDummyHead/SharedDummyHeadSofaSource.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/SharedDummyHead/SharedDummyHeadSofaSource.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/SharedDummyHead/SharedDummyHeadBrirBuilder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/SharedDummyHead/SharedDummyHeadBrirBuilder.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/SharedDummyHead/SharedTrackingModel.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/SharedDummyHead/SharedTrackingModel.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/SharedDummyHead/RigidSphereHrtf.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/SharedDummyHead/RigidSphereHrtf.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/SharedDummyHead/GeometrySharedHrtf.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/SharedDummyHead/GeometrySharedHrtf.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Design/Models/XtcControlPoint.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Design/Models/XtcDesignContext.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Design/Models/XtcDesignContext.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Design/Models/XtcRawMetrics.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Design/Models/XtcRawState.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Evaluation/CrossDirectMetric.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Evaluation/CrossDirectMetric.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Evaluation/AnalysisDisplayPolicy.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Evaluation/FractionalOctaveSmoothing.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Evaluation/XtcAnalysis.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Evaluation/XtcAnalysis.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Evaluation/PredictedResponse.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Xtc/Evaluation/PredictedResponse.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Math/ComplexMatrix2x2.h
    ${CMAKE_CURRENT_SOURCE_DIR}/JuceIncludes.h
)

add_library(xtc_core STATIC ${XTC_CORE_SOURCES})
target_sources(xtc_core PRIVATE
    Convolution/LowLatencyPartitionedConvolver.h Convolution/LowLatencyPartitionedConvolver.cpp
    Spatialization/NextGenStereoPipeline.h Spatialization/NextGenStereoPipeline.cpp
    HeadTracking/RobustPoseTracker.h HeadTracking/RobustPoseTracker.cpp
    AdaptiveXtc/SpeakerProtectionProcessor.h AdaptiveXtc/SpeakerProtectionProcessor.cpp
    Measurements/MultiHeadphoneIemBridgeEq.cpp
    Spatialization/HeadphoneHpTfProcessor.h Spatialization/HeadphoneHpTfProcessor.cpp
    Spatialization/VocalLockUpmixer.h Spatialization/VocalLockUpmixer.cpp
    Spatialization/DualPathUpmixer.h Spatialization/DualPathUpmixer.cpp
    AdaptiveXtc/PlanarXtcFir.h
    AdaptiveXtc/AsymmetricRoomXtcRenderer.h AdaptiveXtc/AsymmetricRoomXtcRenderer.cpp
    AdaptiveXtc/MultiListener3PersonXtcRenderer.h AdaptiveXtc/MultiListener3PersonXtcRenderer.cpp
    AdaptiveXtc/MasterFlagshipV2Renderer.h AdaptiveXtc/MasterFlagshipV2Renderer.cpp
    AdaptiveXtc/MasterFlagshipXtcRenderer.h AdaptiveXtc/MasterFlagshipXtcRenderer.cpp
    Spatialization/FrontalExternalizationProcessor.h Spatialization/FrontalExternalizationProcessor.cpp
    Diagnostics/BlindBrirQualityVerifier.h Diagnostics/BlindBrirQualityVerifier.cpp
    AdaptiveXtc/SpeakerHeadphoneBridge.h AdaptiveXtc/SpeakerHeadphoneBridge.cpp
    AdaptiveXtc/MultiRateXtcRenderer.h AdaptiveXtc/MultiRateXtcRenderer.cpp
    Diagnostics/BrirQualityVerifier.h Diagnostics/BrirQualityVerifier.cpp
    Spatialization/Fine32DynamicRenderer.h Spatialization/Fine32DynamicRenderer.cpp
    Spatialization/NearfieldDistanceProcessor.h Spatialization/NearfieldDistanceProcessor.cpp
    Spatialization/DynamicVirtualRoomProcessor.h Spatialization/DynamicVirtualRoomProcessor.cpp
    Spatialization/BayesianHrtfSelector.h Spatialization/BayesianHrtfSelector.cpp
    RoomCorrection/HybridArtifact.cpp RoomCorrection/HybridRoom.cpp RoomCorrection/AutoRoomCalibrator.h RoomCorrection/AutoRoomCalibrator.cpp
    Xtc/Adaptive/AnchorXtcRenderer.h Xtc/Adaptive/AnchorXtcRenderer.cpp)
if(MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    set_property(SOURCE AdaptiveXtc/AsymmetricRoomXtcRenderer.cpp AdaptiveXtc/MultiListener3PersonXtcRenderer.cpp AdaptiveXtc/MasterFlagshipV2Renderer.cpp
        AdaptiveXtc/MultiRateXtcRenderer.cpp AdaptiveXtc/MasterFlagshipXtcRenderer.cpp Spatialization/FrontalExternalizationProcessor.cpp
        Spatialization/Fine32DynamicRenderer.cpp Xtc/Adaptive/AnchorXtcRenderer.cpp
        APPEND PROPERTY COMPILE_OPTIONS /arch:AVX2)
endif()

target_include_directories(xtc_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(xtc_core
    PRIVATE
        sparc_response_data
        xtc_libmysofa
        ${XTC_COMMON_JUCE_LIBS}
)

# Header-only Eigen is used by offline MIMO design, never loaded at runtime.
find_path(SPARC_EIGEN_DIR Eigen/Core
    HINTS ENV EIGEN3_INCLUDE_DIR "${CMAKE_BINARY_DIR}/_deps/eigen-3.4.0"
    PATH_SUFFIXES eigen3)
if(NOT SPARC_EIGEN_DIR)
    message(FATAL_ERROR "Set EIGEN3_INCLUDE_DIR to Eigen 3.4 or run cmake -P scripts/prepare-eigen.cmake from desktop.")
endif()
set(mimo_native_sources
    RoomCorrection/AdaptiveBass.cpp
    Mimo/Native/Dataset.cpp Mimo/Native/Solve.cpp
    Mimo/Native/Filters.cpp Mimo/Native/Equalizer.cpp
    Mimo/Native/Optimizer.cpp Mimo/Native/Temporal.cpp Mimo/Native/Refinement.cpp
    Mimo/Native/Diagnostics.cpp Mimo/Native/Evaluation.cpp Mimo/Native/Artifact.cpp
    Mimo/MimoAuthoring.cpp)
target_sources(xtc_core PRIVATE ${mimo_native_sources})
set_source_files_properties(${mimo_native_sources} PROPERTIES
    INCLUDE_DIRECTORIES "${SPARC_EIGEN_DIR}"
    COMPILE_DEFINITIONS "EIGEN_MPL2_ONLY;EIGEN_DONT_PARALLELIZE"
    COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:MSVC>:/bigobj>")

xtc_apply_common_definitions(xtc_core)
if(WIN32)
    target_link_libraries(xtc_core PRIVATE bcrypt)
endif()
