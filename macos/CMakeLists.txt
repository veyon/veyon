# SPDX-FileCopyrightText: 2026 Veyon Community
# SPDX-License-Identifier: GPL-2.0-or-later

# Completes the application bundles at install time (Qt frameworks and plugins, QCA plugin, code signatures)
# and provides the "macos-pkg" target which builds an installer package.

set(VEYON_MACOS_CODESIGN_IDENTITY "-" CACHE STRING
	"Code signing identity for the application bundles (\"-\" = ad-hoc, e.g. \"Developer ID Application: Name (TEAMID)\")")
set(VEYON_MACOS_INSTALLER_IDENTITY "" CACHE STRING
	"Signing identity for the installer package (e.g. \"Developer ID Installer: Name (TEAMID)\"), unsigned if empty")

# the Qt${QT_MAJOR_VERSION}::qtpaths target used below is only provided by Qt 6
if(NOT WITH_QT6)
	message(FATAL_ERROR "Building the macOS application bundles requires Qt 6 (WITH_QT6=ON)")
endif()

get_target_property(_qtpaths Qt${QT_MAJOR_VERSION}::qtpaths LOCATION)
get_filename_component(_qt_bin_dir "${_qtpaths}" DIRECTORY)
find_program(VEYON_MACDEPLOYQT NAMES macdeployqt${QT_MAJOR_VERSION} macdeployqt HINTS "${_qt_bin_dir}" REQUIRED)

foreach(_query LIBS PLUGINS TRANSLATIONS)
	execute_process(COMMAND "${_qtpaths}" --query QT_INSTALL_${_query}
		OUTPUT_VARIABLE _qt_install_${_query} OUTPUT_STRIP_TRAILING_WHITESPACE)
endforeach()

# the QCA OpenSSL plugin provides all cryptographic features and is not known to macdeployqt
get_target_property(_qca_location qca-qt${QT_MAJOR_VERSION} LOCATION)
string(REGEX REPLACE "/qca-qt${QT_MAJOR_VERSION}\\.framework/.*" "" _qca_lib_dir "${_qca_location}")
find_file(VEYON_MACOS_QCA_OSSL_PLUGIN libqca-ossl.dylib
	HINTS
		"${_qca_lib_dir}/qt/plugins/crypto"
		"${_qca_lib_dir}/qt${QT_MAJOR_VERSION}/plugins/crypto"
		"${_qca_lib_dir}/qca-qt${QT_MAJOR_VERSION}/crypto"
		"${_qt_install_PLUGINS}/crypto"
	NO_DEFAULT_PATH
	REQUIRED)

# VNC authentication (DES) needs the legacy provider of OpenSSL 3 and newer, which is a loadable module
get_filename_component(_openssl_crypto_library "${OPENSSL_CRYPTO_LIBRARY}" REALPATH)
get_filename_component(_openssl_lib_dir "${_openssl_crypto_library}" DIRECTORY)
find_file(VEYON_MACOS_OPENSSL_LEGACY_PROVIDER legacy.dylib
	HINTS "${_openssl_lib_dir}/ossl-modules"
	NO_DEFAULT_PATH)
if(NOT VEYON_MACOS_OPENSSL_LEGACY_PROVIDER)
	if(OPENSSL_VERSION VERSION_GREATER_EQUAL "3.0")
		message(FATAL_ERROR "legacy provider of OpenSSL not found in ${_openssl_lib_dir}/ossl-modules")
	endif()
	set(VEYON_MACOS_OPENSSL_LEGACY_PROVIDER "")
endif()

if(VEYON_MACOS_CODESIGN_IDENTITY STREQUAL "-")
	set(_entitlements "${CMAKE_CURRENT_SOURCE_DIR}/veyon-adhoc.entitlements")
else()
	set(_entitlements "${CMAKE_CURRENT_SOURCE_DIR}/veyon.entitlements")
endif()

# has to be part of the bundle before it is signed; it is run as root, so it belongs to the bundle only root can modify
install(PROGRAMS uninstall.sh DESTINATION "${VEYON_MACOS_SERVER_BUNDLE_DIR}/veyon-server.app/Contents/Resources")

install(CODE "
	foreach(_bundle_dir \"${VEYON_MACOS_BUNDLE_DIR}\" \"${VEYON_MACOS_SERVER_BUNDLE_DIR}\")
		execute_process(
			COMMAND /bin/sh \"${CMAKE_CURRENT_SOURCE_DIR}/deploy-bundles.sh\"
				\"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/\${_bundle_dir}\"
				\"${VEYON_MACDEPLOYQT}\"
				\"${_qt_install_LIBS}\"
				\"${_qt_install_PLUGINS}\"
				\"${VEYON_MACOS_QCA_OSSL_PLUGIN}\"
				\"${VEYON_MACOS_OPENSSL_LEGACY_PROVIDER}\"
				\"${_qt_install_TRANSLATIONS}\"
				\"${VEYON_MACOS_CODESIGN_IDENTITY}\"
				\"${_entitlements}\"
			RESULT_VARIABLE _deploy_result)
		if(NOT _deploy_result EQUAL 0)
			message(FATAL_ERROR \"Completing the application bundles failed\")
		endif()
	endforeach()
")

# The package is built from what "cmake --install" produces, so build everything first
# (cmake --build <dir> && cmake --build <dir> --target macos-pkg).
if(CMAKE_OSX_ARCHITECTURES)
	string(REPLACE ";" "," _veyon_pkg_architectures "${CMAKE_OSX_ARCHITECTURES}")
	list(LENGTH CMAKE_OSX_ARCHITECTURES _veyon_pkg_architecture_count)
	if(_veyon_pkg_architecture_count GREATER 1)
		set(_veyon_pkg_suffix "universal")
	else()
		set(_veyon_pkg_suffix "${_veyon_pkg_architectures}")
	endif()
else()
	set(_veyon_pkg_architectures "${CMAKE_SYSTEM_PROCESSOR}")
	set(_veyon_pkg_suffix "${CMAKE_SYSTEM_PROCESSOR}")
endif()
set(VEYON_MACOS_PKG "${CMAKE_BINARY_DIR}/veyon-${VERSION_STRING}-macos-${_veyon_pkg_suffix}.pkg")
add_custom_target(macos-pkg
	COMMAND /bin/sh "${CMAKE_CURRENT_SOURCE_DIR}/build-pkg.sh"
		"${CMAKE_COMMAND}"
		"${CMAKE_BINARY_DIR}"
		"${CMAKE_CURRENT_SOURCE_DIR}"
		"${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}"
		"${_veyon_pkg_architectures}"
		"${VEYON_MACOS_CODESIGN_IDENTITY}"
		"${VEYON_MACOS_INSTALLER_IDENTITY}"
		"${VEYON_MACOS_PKG}"
	COMMENT "Building ${VEYON_MACOS_PKG}"
	USES_TERMINAL
	VERBATIM)
