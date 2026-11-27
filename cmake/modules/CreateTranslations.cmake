# CreateTranslations.cmake - Copyright (c) 2020-2026 Tobias Junghans
#
# description: create Qt translation files
# usage: create_translations(<TS FILES> <SOURCE FILES>)

include(MacOSBundleHelpers)

function(create_translations name ts_files source_files)

	if(NOT WITH_TRANSLATIONS)
		add_custom_target("${name}-translations")
		return()
	endif()

	set(qm_targets "")
	foreach(ts_file ${ts_files})
		string(REPLACE "${CMAKE_CURRENT_SOURCE_DIR}/" "" ts_filename "${ts_file}")
		string(REPLACE ".ts" "" basename "${ts_filename}")
		set(ts_target "${basename}_ts")
		set(qm_target "${basename}_qm")
		set(qm_file "${CMAKE_CURRENT_BINARY_DIR}/${basename}.qm")
		add_custom_command(OUTPUT ${ts_file}
			COMMAND Qt${QT_MAJOR_VERSION}::lupdate -locations none -no-obsolete ${source_files} -ts ${ts_file}
			DEPENDS ${source_files})
		add_custom_target(${ts_target} DEPENDS ${ts_file})
		# add command and target for generating/updating QM file if TS file is newer or no QM file exists yet
		add_custom_command(OUTPUT ${qm_file}
			COMMAND Qt${QT_MAJOR_VERSION}::lrelease ${ts_file} -qm ${qm_file}
			DEPENDS ${ts_file})
		add_custom_target(${qm_target} DEPENDS ${qm_file})

		list(APPEND qm_targets "${qm_target}")

		if(APPLE)
			veyon_macos_install_to_bundles(Resources/translations FILES ${qm_file})
		else()
			install(FILES ${qm_file} DESTINATION ${VEYON_INSTALL_DATA_DIR}/translations)
		endif()
	endforeach()

	add_custom_target("${name}-translations" ALL DEPENDS "${qm_targets}")

endfunction()
