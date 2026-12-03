# SPDX-FileCopyrightText: 2026 Veyon Community
# SPDX-License-Identifier: GPL-2.0-or-later

# MacOSBundleHelpers.cmake
#
# description: install files and targets into the macOS application bundles
# usage: veyon_macos_install_to_bundles(<DIRECTORY BELOW Contents> [BUNDLES <BUNDLES>] [TARGETS <TARGETS>] [FILES <FILES>])
#
# Every application bundle is self-contained, so shared code (core library, plugins, helper programs)
# and data are installed into all bundles listed in VEYON_MACOS_BUNDLES unless BUNDLES is given.

# usage: veyon_macos_bundle_dir(<VARIABLE> <BUNDLE>) - install directory of a bundle relative to the prefix
function(veyon_macos_bundle_dir VARIABLE BUNDLE)
	if(BUNDLE STREQUAL "veyon-server")
		set(${VARIABLE} "${VEYON_MACOS_SERVER_BUNDLE_DIR}" PARENT_SCOPE)
	else()
		set(${VARIABLE} "${VEYON_MACOS_BUNDLE_DIR}" PARENT_SCOPE)
	endif()
endfunction()

function(veyon_macos_install_to_bundles SUBDIR)
	if(NOT APPLE)
		return()
	endif()

	cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "BUNDLES;TARGETS;FILES")

	if(NOT arg_BUNDLES)
		set(arg_BUNDLES ${VEYON_MACOS_BUNDLES})
	endif()

	foreach(bundle ${arg_BUNDLES})
		veyon_macos_bundle_dir(bundle_dir ${bundle})
		set(destination "${bundle_dir}/${bundle}.app/Contents/${SUBDIR}")
		if(arg_TARGETS)
			install(TARGETS ${arg_TARGETS}
				RUNTIME DESTINATION "${destination}"
				LIBRARY DESTINATION "${destination}")
		endif()
		if(arg_FILES)
			install(FILES ${arg_FILES} DESTINATION "${destination}")
		endif()
	endforeach()
endfunction()
