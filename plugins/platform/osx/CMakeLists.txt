# SPDX-FileCopyrightText: 2026 Veyon Community
# SPDX-License-Identifier: GPL-2.0-or-later

include(BuildVeyonPlugin)

build_veyon_plugin(osx-platform
	NAME OsXPlatform
	SOURCES
	OsXPlatformPlugin.cpp
	OsXCoreFunctions.cpp
	OsXCoreNative.mm
	OsXEventTap.cpp
	OsXFilesystemFunctions.cpp
	OsXInputDeviceFunctions.cpp
	OsXKeyboardShortcutTrapper.mm
	OsXNetworkFunctions.cpp
	OsXNetworkNative.mm
	OsXLaunchd.cpp
	OsXLaunchdNative.mm
	OsXServiceCore.cpp
	OsXServiceFunctions.cpp
	OsXSessionFunctions.cpp
	OsXUserFunctions.cpp
	OsXUserNative.mm
	../common/PlatformSessionManager.cpp
	../common/PlatformSessionManager.h
	OsXPlatformPlugin.h
	OsXCoreFunctions.h
	OsXCoreNative.h
	OsXEventTap.h
	OsXFilesystemFunctions.h
	OsXInputDeviceFunctions.h
	OsXKeyboardShortcutTrapper.h
	OsXNetworkFunctions.h
	OsXNetworkNative.h
	OsXLaunchd.h
	OsXServiceCore.h
	OsXServiceFunctions.h
	OsXSessionFunctions.h
	OsXUserFunctions.h
	OsXUserNative.h
	)

target_include_directories(osx-platform PRIVATE ../common)

target_link_libraries(osx-platform PRIVATE
	Qt${QT_MAJOR_VERSION}::Core
	Qt${QT_MAJOR_VERSION}::Gui
	Qt${QT_MAJOR_VERSION}::Network
	)

target_link_libraries(osx-platform PRIVATE
	"-framework ApplicationServices"
	"-framework AppKit"
	"-framework Carbon"
	"-framework Security"
	"-framework SystemConfiguration"
	)

# OsXKeyboardShortcutTrapper.mm: needs NSWorkspace, built like OsXCoreNative.mm
set_source_files_properties(OsXKeyboardShortcutTrapper.mm PROPERTIES
	LANGUAGE CXX
	COMPILE_OPTIONS "-x;objective-c++;-fobjc-arc"
	SKIP_PRECOMPILE_HEADERS ON
	SKIP_UNITY_BUILD_INCLUSION ON)

# OsXCoreNative.mm: AppKit, IOKit power assertions, AppleEvents. Compiled as CXX in Objective-C++ mode
# so that the shared C++ precompiled header and unity build are simply not used for it.
set_source_files_properties(OsXCoreNative.mm PROPERTIES
	LANGUAGE CXX
	COMPILE_OPTIONS "-x;objective-c++;-fobjc-arc"
	SKIP_PRECOMPILE_HEADERS ON
	SKIP_UNITY_BUILD_INCLUSION ON)
target_link_libraries(osx-platform PRIVATE "-framework Foundation" "-framework AppKit" "-framework IOKit" "-framework CoreServices")

# OsXNetworkNative.mm: CoreWLAN (Wi-Fi transmit rate), built like OsXCoreNative.mm
set_source_files_properties(OsXNetworkNative.mm PROPERTIES
	LANGUAGE CXX
	COMPILE_OPTIONS "-x;objective-c++;-fobjc-arc"
	SKIP_PRECOMPILE_HEADERS ON
	SKIP_UNITY_BUILD_INCLUSION ON)
target_link_libraries(osx-platform PRIVATE "-framework Foundation" "-framework CoreWLAN")

# OsXUserNative.mm: OpenDirectory password verification, built like OsXCoreNative.mm
set_source_files_properties(OsXUserNative.mm PROPERTIES
	LANGUAGE CXX
	COMPILE_OPTIONS "-x;objective-c++;-fobjc-arc"
	SKIP_PRECOMPILE_HEADERS ON
	SKIP_UNITY_BUILD_INCLUSION ON)
target_link_libraries(osx-platform PRIVATE "-framework Foundation" "-framework OpenDirectory")

# OsXLaunchd.cpp / OsXLaunchdNative.mm: launchd jobs (SMJobCopyDictionary, SMAppService statusForLegacyURL)
set_source_files_properties(OsXLaunchdNative.mm PROPERTIES
	LANGUAGE CXX
	COMPILE_OPTIONS "-x;objective-c++;-fobjc-arc"
	SKIP_PRECOMPILE_HEADERS ON
	SKIP_UNITY_BUILD_INCLUSION ON)
target_link_libraries(osx-platform PRIVATE "-framework Foundation" "-framework ServiceManagement" "-framework CoreFoundation")

# test builds: OsXServiceFunctions::install() refuses to register the real system service
if(WITH_TESTS)
	target_compile_definitions(osx-platform PRIVATE VEYON_OSX_TEST_BUILD)
endif()
