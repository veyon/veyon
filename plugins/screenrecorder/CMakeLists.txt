cmake_minimum_required(VERSION 3.18)

set(SCREENRECORDER_SOURCES
	ScreenRecorderFeaturePlugin.cpp
	ScreenRecorderFeaturePlugin.h
	ScreenRecorderConfiguration.h
	ScreenRecorderConfigurationPage.cpp
	ScreenRecorderConfigurationPage.h
	ScreenRecordingSession.cpp
	ScreenRecordingSession.h
	SessionUserFolders.cpp
	SessionUserFolders.h
	VeyonAdapter.cpp
	VeyonAdapter.h
	VideoEncoder.cpp
	VideoEncoder.h
	screenrecorder.qrc
	)

if(EXISTS "${CMAKE_SOURCE_DIR}/cmake/modules/BuildVeyonPlugin.cmake")
	include(BuildVeyonPlugin)

	build_veyon_plugin(screenrecorder
		NAME ScreenRecorder
		SOURCES ${SCREENRECORDER_SOURCES})

	if(WIN32)
		target_link_libraries(screenrecorder PRIVATE wtsapi32 advapi32)
	endif()

	return()
endif()

project(ScreenRecorder VERSION 1.0.2 LANGUAGES CXX RC)
include(cmake/StandaloneVeyonPlugin.cmake)
