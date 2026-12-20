add_library(sparc_virtual_avr STATIC
    AvrDecode.cpp AvrBootstrap.cpp VirtualAvrInput.cpp OutputSafety.cpp WindowsInputFormat.cpp)
target_compile_features(sparc_virtual_avr PUBLIC cxx_std_20)
target_include_directories(sparc_virtual_avr PUBLIC ".."
    PRIVATE "../../../../../src/core")
if(WIN32)
    target_link_libraries(sparc_virtual_avr PUBLIC ole32 cfgmgr32 advapi32 windowsapp)
endif()
