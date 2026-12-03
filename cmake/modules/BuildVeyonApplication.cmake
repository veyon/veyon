# BuildVeyonApplication.cmake - Copyright (c) 2019-2026 Tobias Junghans
#
# description: build Veyon application
# usage: build_veyon_application(<NAME> <SOURCES>)
include (WindowsBuildHelpers)

include (MacOSBundleHelpers)

function(build_veyon_application TARGET)
	cmake_parse_arguments(PARSE_ARGV 1 arg
		"CONSOLE;NO_BUNDLE;REQUIRE_ADMINISTRATOR_PRIVILEGES"
		"NAME;DESCRIPTION;WINDOWS_ICON"
		"SOURCES;MACOS_BUNDLES")

	if(VEYON_BUILD_ANDROID)
		add_library(${TARGET} SHARED ${arg_SOURCES})
	elseif(APPLE)
		if(arg_NO_BUNDLE)
			add_executable(${TARGET} ${arg_SOURCES})
		else()
			add_executable(${TARGET} MACOSX_BUNDLE ${arg_SOURCES})
		endif()
	else()
		add_executable(${TARGET} ${arg_SOURCES})
	endif()
	target_include_directories(${TARGET} PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src)
	set_target_properties(${TARGET} PROPERTIES COMPILE_OPTIONS "${CMAKE_COMPILE_OPTIONS_PIE}")
	set_target_properties(${TARGET} PROPERTIES LINK_OPTIONS "${CMAKE_LINK_OPTIONS_PIE}")
	target_link_libraries(${TARGET} PRIVATE veyon-core)
	set_default_target_properties(${TARGET})
	if(WITH_PCH)
		target_precompile_headers(${TARGET} REUSE_FROM veyon-application-pch)
	endif()
	if (VEYON_BUILD_WINDOWS)
		add_windows_resources(${TARGET} ${ARGN})
	endif()

	if(APPLE)
		if(arg_NO_BUNDLE)
			# helper programs live next to the main executable of the bundles using them
			veyon_macos_install_to_bundles(MacOS TARGETS ${TARGET} BUNDLES ${arg_MACOS_BUNDLES})
		else()
			string(REPLACE "-" "" _veyon_bundle_suffix "${TARGET}")
			set(_veyon_bundle_icon "${CMAKE_SOURCE_DIR}/resources/icons/${TARGET}.icns")
			target_sources(${TARGET} PRIVATE "${_veyon_bundle_icon}")
			set_source_files_properties("${_veyon_bundle_icon}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)

			set_target_properties(${TARGET} PROPERTIES
				MACOSX_BUNDLE TRUE
				MACOSX_BUNDLE_BUNDLE_NAME "Veyon ${arg_NAME}"
				MACOSX_BUNDLE_GUI_IDENTIFIER "io.veyon.${_veyon_bundle_suffix}"
				MACOSX_BUNDLE_ICON_FILE "${TARGET}.icns"
				MACOSX_BUNDLE_INFO_STRING "Veyon ${arg_NAME} ${VERSION_STRING}"
				MACOSX_BUNDLE_SHORT_VERSION_STRING "${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}"
				MACOSX_BUNDLE_LONG_VERSION_STRING "${VERSION_STRING}"
				MACOSX_BUNDLE_BUNDLE_VERSION "${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}"
				MACOSX_BUNDLE_COPYRIGHT "Copyright © 2004-2026 Tobias Junghans / Veyon Solutions"
				MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/macos/MacOSXBundleInfo.plist.in"
			)

			veyon_macos_bundle_dir(_veyon_bundle_dir ${TARGET})
			install(TARGETS ${TARGET} BUNDLE DESTINATION "${_veyon_bundle_dir}")
		endif()
	elseif(NOT VEYON_BUILD_ANDROID)
		install(TARGETS ${TARGET} RUNTIME DESTINATION bin)
	endif()
endfunction()
