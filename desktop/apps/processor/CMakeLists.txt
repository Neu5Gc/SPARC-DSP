add_library(sparc_mimo_ui STATIC Ui/Mimo/MimoDesigner.cpp)
target_sources(sparc_mimo_ui PRIVATE Ui/Settings/BootModePanel.cpp)
target_include_directories(sparc_mimo_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src/shared_ui)
target_link_libraries(sparc_mimo_ui PUBLIC xtc_core ${XTC_COMMON_JUCE_LIBS})
xtc_apply_common_definitions(sparc_mimo_ui)
if(WIN32)
    target_link_libraries(sparc_mimo_ui PRIVATE wbemuuid ole32 oleaut32 shell32 advapi32)
endif()

add_library(sparc_spatial_runtime STATIC
    HeadTracking/PackagedTrackingRuntime.cpp
    Audio/Spatial/MimoPluginHost.cpp
    Audio/Spatial/PreparedBusStage.cpp
    Audio/Spatial/PreparedOutputMatrices.cpp
    Audio/Spatial/OutputMatrixRuntime.cpp
    Audio/Spatial/SpatialGraph.cpp
    Audio/Spatial/SceneRuntime.cpp
    Audio/Spatial/UnifiedSceneGraph.cpp
    Audio/Spatial/RendererPreset.cpp
    Audio/Spatial/SpatialGraphArchive.cpp
    Audio/Spatial/InstalledHeadphoneExport.cpp
    Audio/Spatial/IrExport.cpp)
target_include_directories(sparc_spatial_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sparc_spatial_runtime PUBLIC sparc_mimo_ui xtc_core ${XTC_COMMON_JUCE_LIBS})
if(WIN32)
    target_link_libraries(sparc_spatial_runtime PRIVATE winhttp shell32 ole32 uuid)
endif()
xtc_apply_common_definitions(sparc_spatial_runtime)

set(SPARC_MEASUREMENT_SOURCES
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/LayoutSweepMeasurementComponent.cpp
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/LayoutSweepMeasurementComponent.h
    ${CMAKE_SOURCE_DIR}/apps/measurement/Audio/MeasurementAudioEngine.cpp
    ${CMAKE_SOURCE_DIR}/apps/measurement/Audio/AtmosFilePlayer.cpp
    ${CMAKE_SOURCE_DIR}/apps/measurement/Audio/MeasurementAudioEngine.h
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/MeasurementWindow.cpp
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/MeasurementWindow.h
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/MeasurementComponent.cpp
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/MeasurementComponent.h
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/MeasurementDevicePanel.h
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/OmnidirectionalMeasurementComponent.cpp
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/OmnidirectionalMeasurementComponent.h
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/Common/MeasurementPageLayout.cpp
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/Common/MeasurementPageLayout.h
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/Common/MeasurementResultsControls.h
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/Common/MeasurementLiveMonitorComponent.cpp
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/Common/MeasurementLiveMonitorComponent.h
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/Common/ImpulseWindowSettingsComponent.cpp
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/Common/ImpulseWindowSettingsComponent.h
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/Common/MeasurementResultPlotComponent.cpp
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/Common/MeasurementResultPlotComponent.h
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/Common/MeasurementResultPlotModel.cpp
    ${CMAKE_SOURCE_DIR}/apps/measurement/Ui/Common/MeasurementResultPlotModel.h
)

set(SPARC_PROCESSOR_SOURCES
    Main.cpp
    App/ProcessorApplication.cpp
    App/ProcessorApplication.h
    Audio/Engine/AudioEngine.cpp
    Audio/Engine/AudioEngine.h
    Audio/Convolution/StaticStftProcessor.cpp
    Audio/Convolution/StaticStftProcessor.h
    Audio/Loopback/WasapiLoopbackCapture.cpp
    Audio/Loopback/WasapiLoopbackCapture.h
    Audio/Loopback/CoreAudioProcessTap.h
    Audio/Output/AuxOutputDeviceSink.cpp
    Audio/Output/AuxOutputDeviceSink.h
    Audio/Routing/RoutingDsp.cpp
    Audio/Routing/RoutingDsp.h
    Audio/Routing/InputStageProcessor.cpp
    Audio/Routing/InputStageProcessor.h
    Audio/Routing/OutputChainProcessor.cpp
    Audio/Routing/OutputMimoRuntime.cpp
    Audio/Routing/OutputChainProcessor.h
    Audio/Routing/TrOutputProcessor.cpp
    Audio/Routing/TrOutputProcessor.h
    HeadTracking/OpenTrackUdpReceiver.cpp
    HeadTracking/OpenTrackUdpReceiver.h
    HeadTracking/OpenSeeFaceUdpReceiver.cpp
    HeadTracking/OpenSeeFaceUdpReceiver.h
    HeadTracking/ManagedOpenSeeFaceProcess.cpp
    HeadTracking/ManagedOpenSeeFaceProcess.h
    HeadTracking/ManagedOpenSeeFaceSource.cpp
    HeadTracking/ManagedOpenSeeFaceSource.h
    HeadTracking/HeadTrackingService.cpp
    HeadTracking/HeadTrackingService.h
    Ui/Spatial/SpatialSession.cpp
    Ui/Settings/AudioStatusComponent.cpp
    Ui/Project/ProjectComponent.cpp
    Ui/Project/ProjectController.cpp
    Ui/Spatial/SpatialBrirReviewComponent.cpp
    Ui/Spatial/UpmixComponent.cpp
    Ui/Spatial/SpatialRendererComponent.cpp
    Ui/Spatial/OutputRoutingComponent.cpp
    Ui/Spatial/SpatialPostEqComponent.cpp
 Ui/Spatial/SpatialSweepImportComponent.cpp
 Ui/Spatial/SpatialImpulseImportComponent.cpp
 Ui/Spatial/SpatializerComponent.cpp
 Ui/Spatial/SpatialPreparationAnalysisComponent.cpp
    Ui/Analysis/AnalysisComponent.cpp
    Ui/Analysis/AnalysisComponent.h
    Ui/Analysis/AnalysisPlotPresentation.h
    Ui/Xtc/BandSliderComponent.cpp
    Ui/Xtc/BandSliderComponent.h
    Ui/Xtc/HeadTrackingStatusComponent.cpp
    Ui/Xtc/HeadTrackingStatusComponent.h
    Ui/Xtc/HeadTrackingMonitorComponent.cpp
    Ui/Xtc/HeadTrackingMonitorComponent.h
    Ui/Xtc/HeadTrackingMonitorState.h
    Ui/Xtc/GeneratorSettingsComponent.cpp
    Ui/Xtc/MainComponent.cpp
    Ui/Xtc/MainComponent.h
    Ui/Xtc/MeasurementCacheLoadCoordinator.h
    Ui/Xtc/SharedHrirSettingsComponent.cpp
    Ui/Xtc/SharedHrirSettingsComponent.h
    Ui/Xtc/SharedTrackingSettingsComponent.cpp
    Ui/Xtc/SharedTrackingSettingsComponent.h
    Ui/Xtc/SharedTrackingPosePolicy.h
    Ui/Settings/DebugComponent.cpp
    Ui/Settings/DebugComponent.h
    Ui/Settings/AudioDevicePanelComponent.cpp
    Ui/Settings/AudioDevicePanelComponent.h
    Ui/Settings/HeadTrackingPreferencesComponent.cpp
    Ui/Settings/HeadTrackingPreferencesComponent.h
    Ui/Settings/MicrophoneCalibrationPreferencesComponent.cpp
    Ui/Settings/MicrophoneCalibrationPreferencesComponent.h
    Ui/Settings/OptionsComponent.cpp
    Ui/Settings/OptionsComponent.h
    Ui/Settings/OptionsTerminalComponent.cpp
    Ui/Settings/OptionsTerminalComponent.h
    Ui/Routing/RoutingComponent.cpp
    Ui/Routing/RoutingComponent.h
    Ui/Routing/BusMatrixComponent.cpp
    Ui/Routing/BusMatrixComponent.h
    Ui/Routing/RoutingLayout.cpp
    Ui/Routing/RoutingLayout.h
    Ui/Routing/ChannelPanelComponent.cpp
    Ui/Routing/ChannelPanelComponent.h
    Ui/Routing/PeqEditorComponent.cpp
    Ui/Routing/PeqEditorComponent.h
    Ui/Routing/RoutingInteractionController.cpp
    Ui/Routing/RoutingInteractionController.h
    Ui/Routing/RoutingToolbarComponents.cpp
    Ui/Routing/PlaybackOutputController.cpp
    Ui/Routing/RoutingToolbarComponents.h
    Ui/RoomCorrection/HardwareOutputProcessingComponent.cpp
    Ui/RoomCorrection/HardwareOutputProcessingComponent.h
    Ui/RoomCorrection/FilterDesignComponent.cpp
    Ui/RoomCorrection/StagedRoomCorrectionComponent.cpp
    Ui/RoomCorrection/StagedRoomCorrectionPage.cpp
    Ui/RoomCorrection/FilterDesignComponent.h
    Ui/MainWindow/ProcessorWindow.cpp
    Ui/Export/IrExportComponent.cpp
    Ui/MainWindow/ProcessorWindow.h
)

set(SPARC_APPLE_APP_ARGS)
if (APPLE)
    # The hardened runtime is required for notarization. Without these two entitlements macOS then
    # refuses the microphone without asking, and plug-ins signed by other vendors cannot be loaded.
    set(SPARC_APPLE_APP_ARGS
        ICON_BIG "${CMAKE_SOURCE_DIR}/branding/sparc-dsp-mac.png"
        HARDENED_RUNTIME_ENABLED TRUE
        HARDENED_RUNTIME_OPTIONS
            com.apple.security.device.audio-input
            com.apple.security.cs.disable-library-validation)
endif()

juce_add_gui_app(SPARCDSP
    VERSION ${PROJECT_VERSION}
    PRODUCT_NAME "SPARC DSP"
    COMPANY_NAME "SPARC DSP"
    BUNDLE_ID "com.sparcdsp.app"
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "물리 입력 재생과 스피커·귀 측정에 마이크 입력을 사용합니다."
    PLIST_TO_MERGE "
        <plist>
            <dict>
                <key>LSMinimumSystemVersion</key>
                <string>${CMAKE_OSX_DEPLOYMENT_TARGET}</string>
                <key>CFBundleDevelopmentRegion</key>
                <string>ko</string>
                <key>NSAudioCaptureUsageDescription</key>
                <string>다른 앱의 재생음을 받아 공간 음향과 보정을 적용합니다. SPARC DSP가 내보내는 소리는 받지 않습니다.</string>
            </dict>
        </plist>"
    ${SPARC_APPLE_APP_ARGS}
)

if (WIN32)
    set(SPARC_VERSION_RC_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
    set(SPARC_VERSION_RC_FILE "${SPARC_VERSION_RC_DIR}/SPARCDSPVersion.rc")
    file(MAKE_DIRECTORY "${SPARC_VERSION_RC_DIR}")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/App/SPARCDSPVersion.rc.in"
        "${SPARC_VERSION_RC_FILE}"
        @ONLY
    )
    # JUCE's generated outer resource file includes this version resource.
    # Keeping it configure-time generated prevents stale Windows metadata when
    # an existing build tree moves to a new product version.
    target_compile_definitions(SPARCDSP
        PRIVATE JUCE_USER_DEFINED_RC_FILE="${SPARC_VERSION_RC_FILE}"
    )
endif()

target_sources(SPARCDSP
    PRIVATE
        ${SPARC_PROCESSOR_SOURCES}
        ${SPARC_MEASUREMENT_SOURCES}
)

if (APPLE)
    target_sources(SPARCDSP
        PRIVATE
            Audio/Loopback/CoreAudioProcessTap.mm
    )
    set_source_files_properties(Audio/Loopback/CoreAudioProcessTap.mm
        PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
endif()

target_include_directories(SPARCDSP
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/apps/measurement
        ${CMAKE_SOURCE_DIR}/apps/measurement/Audio
        ${CMAKE_SOURCE_DIR}/apps/measurement/Ui
        ${CMAKE_SOURCE_DIR}/src/shared_ui
)

target_link_libraries(SPARCDSP
    PRIVATE
        xtc_core
        sparc_spatial_runtime
        ${XTC_COMMON_JUCE_LIBS}
)

if (WIN32)
    target_link_libraries(SPARCDSP
        PRIVATE
            ole32
            uuid
    )
endif()

xtc_apply_common_definitions(SPARCDSP)

target_link_libraries(SPARCDSP PRIVATE sparc_virtual_avr)

if (APPLE)
    set(SPARC_RESOURCE_DIR "$<TARGET_BUNDLE_CONTENT_DIR:SPARCDSP>/Resources")
else()
    set(SPARC_RESOURCE_DIR "$<TARGET_FILE_DIR:SPARCDSP>")
endif()

add_custom_command(TARGET SPARCDSP POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SPARC_RESOURCE_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/AizuEleWOF@48000.sofa" "${SPARC_RESOURCE_DIR}"
    VERBATIM)

# MIMO runs in the native core. Only the option schema is an app resource.
set(mimo_source "${CMAKE_SOURCE_DIR}/tools/lowband_mimo_generator")
set(mimo_out "${SPARC_RESOURCE_DIR}/mimo")
add_custom_target(sparc_mimo_resources
    COMMAND ${CMAKE_COMMAND} -E make_directory "${mimo_out}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${mimo_source}/app_schema.json" "${mimo_out}/"
    VERBATIM)
add_dependencies(SPARCDSP sparc_mimo_resources)
