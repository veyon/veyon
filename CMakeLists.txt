cmake_minimum_required(VERSION 3.18.0)
message("Using CMake ${CMAKE_VERSION}")

project(veyon)

option(WITH_CORE_ONLY "Build core library only" OFF)
option(WITH_ADDONS "Build add-ons" OFF)
option(WITH_TRANSLATIONS "Build translation files" ON)
option(WITH_TESTS "Build tests and integrate runtime test extensions" OFF)
option(WITH_LTO "Build with link-time optimization" ON)
option(WITH_PCH "Reduce compile time by using precompiled headers" ON)
option(WITH_UNITY_BUILD "Reduce compile time by using cmake unity builds" ON)
option(WITH_STACK_PROTECTION "Build with -fstack-protector-strong" ON)
option(WITH_ADDRESS_SANITIZER "Build with address sanitizer" OFF)
option(WITH_THREAD_SANITIZER "Build with thread sanitizer" OFF)
option(WITH_UB_SANITIZER "Build with undefined behavior sanitizer" OFF)
option(WITH_FUZZERS "Build LLVM fuzzer tests (implies WITH_TESTS=ON)" OFF)
if(APPLE)
	# the VNC server and client are built from 3rdparty/libvncserver with only the features Veyon needs
	option(WITH_BUNDLED_LIBVNC "Build with bundled LibVNCServer/Client" ON)
else()
	option(WITH_BUNDLED_LIBVNC "Build with bundled LibVNCServer/Client" OFF)
endif()
option(WITH_WEBAPI "Build WebAPI plugin" ON)

set(CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake/modules ${CMAKE_MODULE_PATH})
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
	set(VEYON_DEBUG TRUE)
elseif(NOT CMAKE_BUILD_TYPE OR CMAKE_BUILD_TYPE STREQUAL "None")
	set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS 1)

include(AddFileDependencies)
include(CheckCSourceCompiles)
include(CheckIncludeFiles)
include(CheckFunctionExists)
include(CheckPIESupported)
include(CheckSymbolExists)
include(CheckTypeSize)
include(GNUInstallDirs)
include(ConfigureFiles)
include(PchHelpers)
include(ProcessorCount)
include(SetDefaultTargetProperties)

set(VERSION_STRING "$ENV{CI_COMMIT_TAG}")
if (VERSION_STRING STREQUAL "")
	set(VERSION_STRING "$ENV{GITHUB_REF_NAME}")
endif()
if (NOT VERSION_STRING MATCHES "^v.*")
	set(VERSION_STRING "")
endif()

if(VERSION_STRING STREQUAL "")
	set(VERSION_MAJOR 4)
	set(VERSION_MINOR 11)
	set(VERSION_PATCH 6)
	set(VERSION_BUILD 0)
	set(VERSION_STRING "${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}")
else()
	string(REGEX REPLACE "^v([0-9]+)\\..*" "\\1" VERSION_MAJOR "${VERSION_STRING}")
	string(REGEX REPLACE "^v[0-9]+\\.([0-9]+).*" "\\1" VERSION_MINOR "${VERSION_STRING}")
	string(REGEX REPLACE "^v[0-9]+\\.[0-9]+\\.([0-9]+).*" "\\1" VERSION_PATCH "${VERSION_STRING}")
	set(VERSION_BUILD 0)
	# remove leading character from tag name
	string(REPLACE "v" "" VERSION_STRING "${VERSION_STRING}")
endif()

find_package(Git)

if(GIT_FOUND)
	# determine build number to use in NSIS installer and resource files
	execute_process(COMMAND "${GIT_EXECUTABLE}" describe --tags
		COMMAND cut -d "-" -f2
		WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
		OUTPUT_STRIP_TRAILING_WHITESPACE
		OUTPUT_VARIABLE VERSION_BUILD)
	if(NOT VERSION_BUILD GREATER 0)
		set(VERSION_BUILD 0)
	endif()

	# Get list of all committers from git history, ordered by number of commits.
	# The CONTRIBUTORS file is used by AboutDialog. This information can be provided
	# with -DCONTRIBUTORS=/path/to/CONTRIBUTORS instead. For instance, to generate
	# this file for version 3.0.2, the command is:
	#   git shortlog -sne v3.0.2 | cut -c8-
	set(CONTRIBUTORS "${CMAKE_BINARY_DIR}/CONTRIBUTORS")
	if(NOT EXISTS "${CONTRIBUTORS}")
		execute_process(COMMAND "${GIT_EXECUTABLE}" shortlog -s d160d147165271516589c304cb1b8f5e48f8527d..HEAD
			COMMAND cut -c8-
			COMMAND sort -f
			OUTPUT_FILE "${CONTRIBUTORS}"
			WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
			TIMEOUT 10)
	endif()
endif()

# set up basic platform variables
if(WIN32)
	set(VEYON_BUILD_WINDOWS 1)
	if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
		set(VEYON_BUILD_WIN64 1)
		set(VEYON_WINDOWS_ARCH "win64")
	else()
		set(VEYON_BUILD_WIN32 1)
		set(VEYON_WINDOWS_ARCH "win32")
	endif()
	add_definitions(-DUNICODE -D_UNICODE)
	set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wno-attributes")
	set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-attributes")
endif()
if(APPLE)
	set(VEYON_BUILD_APPLE 1)
	set(CMAKE_MACOSX_RPATH ON)
endif()
if(UNIX AND NOT ANDROID AND NOT APPLE)
	set(VEYON_BUILD_LINUX 1)
endif()
if(ANDROID)
	set(VEYON_BUILD_ANDROID 1)
endif()

# set up library and plugin path variables
if(VEYON_BUILD_ANDROID)
	set(CMAKE_INSTALL_PREFIX "/")
	set(VEYON_LIB_DIR "libs/${ANDROID_ABI}")
	set(VEYON_INSTALL_PLUGIN_DIR "${VEYON_LIB_DIR}/veyon")
	set(VEYON_INSTALL_DATA_DIR "${CMAKE_INSTALL_DATADIR}/veyon")
	set(VEYON_PLUGIN_DIR "")
	set(VEYON_TRANSLATIONS_DIR "/translations")
else()
	if(CMAKE_INSTALL_LIBDIR)
		set(VEYON_LIB_DIR "${CMAKE_INSTALL_LIBDIR}/veyon" CACHE INTERNAL "Veyon library directory")
	else()
		set(VEYON_LIB_DIR lib/veyon CACHE INTERNAL "Veyon library directory")
	endif()

	set(VEYON_INSTALL_PLUGIN_DIR "${VEYON_LIB_DIR}")
	set(VEYON_INSTALL_DATA_DIR "${CMAKE_INSTALL_DATADIR}/veyon")

	if(WIN32)
		set(VEYON_PLUGIN_DIR "plugins")
		set(VEYON_TRANSLATIONS_DIR "translations")
	elseif(APPLE)
		# self-contained application bundles: everything is looked up relative to Contents/MacOS
		set(VEYON_MACOS_BUNDLE_DIR "Applications/Veyon")
		# veyon-server.app contains everything which runs as root or with administrator privileges (service,
		# command line tool), so it is installed where only root can modify the directories leading to it -
		# /Applications is writable by all members of group admin
		set(VEYON_MACOS_SERVER_BUNDLE_DIR "Library/Application Support/Veyon")
		set(VEYON_MACOS_BUNDLES veyon-server veyon-master veyon-configurator)
		set(VEYON_PLUGIN_DIR "../PlugIns/veyon")
		set(VEYON_TRANSLATIONS_DIR "../Resources/translations")
		set(VEYON_MACOS_UI_ELEMENT false)
		# without an explicit deployment target the result runs on the build system's macOS release or newer
		if(CMAKE_OSX_DEPLOYMENT_TARGET)
			set(VEYON_MACOS_MINIMUM_SYSTEM_VERSION "${CMAKE_OSX_DEPLOYMENT_TARGET}")
		else()
			execute_process(COMMAND sw_vers -productVersion OUTPUT_VARIABLE VEYON_MACOS_MINIMUM_SYSTEM_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE)
			string(REGEX REPLACE "^([0-9]+)\\..*" "\\1.0" VEYON_MACOS_MINIMUM_SYSTEM_VERSION "${VEYON_MACOS_MINIMUM_SYSTEM_VERSION}")
		endif()
	else()
		set(VEYON_PLUGIN_DIR "../${VEYON_LIB_DIR}")
		set(VEYON_TRANSLATIONS_DIR "../share/veyon/translations")
	endif()
endif()


# find required Qt modules
option(WITH_QT6 "Build for Qt 6" ON)
if(WITH_QT6)
	set(QT_MAJOR_VERSION 6)
	find_package(Qt6 COMPONENTS
		Core
		Core5Compat
		Concurrent
		Gui
		Widgets
		Network
		REQUIRED)
	if(WITH_TRANSLATIONS)
		find_package(Qt6 COMPONENTS LinguistTools REQUIRED)
	endif()
else()
	set(QT_MAJOR_VERSION 5)
	find_package(Qt5 5.15 COMPONENTS
		Core
		Concurrent
		Gui
		Widgets
		Network
		REQUIRED)
	if(WITH_TRANSLATIONS)
		find_package(Qt5LinguistTools REQUIRED)
	endif()
endif()

if(WITH_BUNDLED_LIBVNC)
	set(libvncserver_SOURCE_DIR ${CMAKE_SOURCE_DIR}/3rdparty/libvncserver)
	set(libvncserver_BINARY_DIR ${CMAKE_BINARY_DIR}/3rdparty/libvncserver)

	message("Checking for LibVNCServer/LibVNCClient dependencies")
	find_package(ZLIB REQUIRED)
	find_package(PNG REQUIRED)
	find_package(JPEG REQUIRED)
	find_package(LZO REQUIRED)
	set(CMAKE_THREAD_PREFER_PTHREAD TRUE)
	find_package(Threads REQUIRED)

	message("Configuring bundled LibVNCServer/LibVNCClient at ${libvncserver_SOURCE_DIR}")
	# the options below are meant for the libvncserver subproject only; keep Veyon's own WITH_TESTS
	set(VEYON_SAVED_WITH_TESTS ${WITH_TESTS})
	set(WITH_EXAMPLES OFF)
	set(WITH_FFMPEG OFF)
	set(WITH_GCRYPT OFF)
	set(WITH_GNUTLS OFF)
	set(WITH_GTK OFF)
	set(WITH_LIBSSHTUNNEL OFF)
	set(WITH_QT OFF)
	set(WITH_SASL OFF)
	set(WITH_SDL OFF)
	set(WITH_SYSTEMD OFF)
	set(WITH_TESTS OFF)
	set(WITH_TIGHTVNC_FILETRANSFER OFF)
	set(WITH_XCB OFF)
	set(LIBVNCSERVER_INSTALL OFF)
	if(APPLE)
		# Veyon only speaks plain RFB
		set(WITH_WEBSOCKETS OFF)
	endif()

	add_subdirectory(${libvncserver_SOURCE_DIR})
	set(WITH_TESTS ${VEYON_SAVED_WITH_TESTS})

	if(APPLE)
		# WITH_TESTS above only applies to LibVNCServer, Veyon's own option of the same name is used from here on
		unset(WITH_TESTS)
	endif()

	set_default_target_properties(vncclient)
	set_default_target_properties(vncserver)

	target_compile_options(vncclient PRIVATE "-Wno-unused-function;-Wno-unused-variable;-Wno-deprecated-declarations")
	target_compile_options(vncserver PRIVATE "-Wno-deprecated-declarations;-Wno-unused-function;-Wno-unused-variable;-Wno-unused-but-set-variable;-Wno-discarded-qualifiers;-Wno-unused-result;-Wno-restrict;-Wno-switch;-Wno-maybe-uninitialized")

	target_include_directories(vncclient PUBLIC
		${libvncserver_SOURCE_DIR}/src/common
		${libvncserver_SOURCE_DIR}/include
		${libvncserver_BINARY_DIR}/include)
	target_include_directories(vncserver PUBLIC
		${libvncserver_SOURCE_DIR}/src/common
		${libvncserver_SOURCE_DIR}/include
		${libvncserver_BINARY_DIR}/include)

	set_property(TARGET vncclient PROPERTY PUBLIC_HEADER)
	set_property(TARGET vncserver PROPERTY PUBLIC_HEADER)

	if(APPLE)
		# third-party code and warning options above which Clang does not know
		target_compile_options(vncclient PRIVATE "-Wno-error;-Wno-unknown-warning-option")
		target_compile_options(vncserver PRIVATE "-Wno-error;-Wno-unknown-warning-option")
		# the headers of a LibVNCServer installed by a package manager must never be used with these libraries
		foreach(_libvnc_target vncclient vncserver)
			target_include_directories(${_libvnc_target} BEFORE PUBLIC
				${libvncserver_SOURCE_DIR}/src/common
				${libvncserver_SOURCE_DIR}/include
				${libvncserver_BINARY_DIR}/include)
		endforeach()
		# name of the target exported by LibVNCServer itself, used by 3rdparty/macvnc
		add_library(LibVNCServer::vncserver ALIAS vncserver)
		if(NOT WITH_CORE_ONLY)
			include(MacOSBundleHelpers)
			foreach(_bundle ${VEYON_MACOS_BUNDLES})
				veyon_macos_bundle_dir(_bundle_dir ${_bundle})
				install(TARGETS vncclient vncserver
					LIBRARY DESTINATION "${_bundle_dir}/${_bundle}.app/Contents/Frameworks" NAMELINK_SKIP)
			endforeach()
		endif()
	else()
		install(TARGETS vncclient vncserver LIBRARY DESTINATION "${VEYON_LIB_DIR}")
	endif()
else()
	find_package(LibVNCServer 0.9.14)
	find_package(LibVNCClient 0.9.14)
	if (NOT LibVNCServer_FOUND OR NOT LibVNCClient_FOUND)
		message(FATAL_ERROR "LibVNCServer or LibVNCClient not found – provide development packages or configure with -DWITH_BUNDLED_LIBVNC=ON")
	endif()
endif()

# find required libraries
find_package(Qca-qt${QT_MAJOR_VERSION} REQUIRED)
find_package(OpenSSL REQUIRED)

# find Linux-specific packages
if(VEYON_BUILD_LINUX)
	include(XdgInstall)

	if(NOT SYSTEMD_SERVICE_INSTALL_DIR)
		set(SYSTEMD_SERVICE_INSTALL_DIR /lib/systemd/system)
	endif()
endif()

if(WITH_UNITY_BUILD)
	set(CMAKE_UNITY_BUILD ON)
endif()

if(VEYON_BUILD_WINDOWS)
	set(WITH_LTO OFF)
endif()

if(WITH_LTO)
	ProcessorCount(CPU_COUNT)
	set(GCC_LTO_FLAGS "-flto=${CPU_COUNT} -fno-fat-lto-objects")
endif()

if(WITH_FUZZERS)
	set(WITH_TESTS ON)
endif()

check_pie_supported(LANGUAGES CXX)
if(CMAKE_CXX_LINK_PIE_SUPPORTED)
	set(CMAKE_COMPILE_OPTIONS_PIE "-fPIE")
	set(CMAKE_LINK_OPTIONS_PIE "-pie;-fPIE;-fPIC")
else()
	set(CMAKE_COMPILE_OPTIONS_PIE "-fPIC")
	set(CMAKE_LINK_OPTIONS_PIE "-fPIC")
endif()

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${CFLAGS}")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-exceptions ${CXXFLAGS}")

if(VEYON_DEBUG)
	add_definitions(-DVEYON_DEBUG)
endif()

if(NOT VEYON_DEBUG AND NOT CMAKE_C_FLAGS MATCHES "FORTIFY_SOURCE" AND NOT CMAKE_CXX_FLAGS MATCHES "FORTIFY_SOURCE")
	add_definitions(-D_FORTIFY_SOURCE=2)
endif()

# consumed by veyonconfig.h.in (#cmakedefine VEYON_WITH_TESTS): enables e.g. plugin lookup in the build tree
set(VEYON_WITH_TESTS ${WITH_TESTS})

if(WITH_TESTS)
	enable_testing(TRUE)
	if(WITH_QT6)
		find_package(Qt6 COMPONENTS Test REQUIRED)
	else()
		find_package(Qt5Test REQUIRED)
	endif()
else()
	set(CMAKE_C_VISIBILITY_PRESET hidden)
	set(CMAKE_CXX_VISIBILITY_PRESET hidden)
	set(CMAKE_VISIBILITY_INLINES_HIDDEN 1)
endif()

add_definitions(
	)

file(GLOB_RECURSE IN_FILES RELATIVE ${CMAKE_SOURCE_DIR} "veyonconfig.h.in" "*.desktop.in" "*.policy.in" "*.service.in" "*.nsi.in")
configure_files(${IN_FILES})

set(CMAKE_AUTOMOC TRUE)
set(CMAKE_AUTOUIC TRUE)
set(CMAKE_AUTORCC TRUE)

set(3rdparty_DIR ${CMAKE_SOURCE_DIR}/3rdparty)
set(ultravnc_DIR ${3rdparty_DIR}/ultravnc)
set(libvncserver_DIR ${3rdparty_DIR}/libvncserver)
set(x11vnc_DIR ${3rdparty_DIR}/x11vnc)
set(libfakekey_DIR ${3rdparty_DIR}/libfakekey)
set(qthttpserver_DIR ${3rdparty_DIR}/qthttpserver)

set(CMAKE_SKIP_BUILD_RPATH  FALSE)
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)

if(APPLE)
	set(CMAKE_INSTALL_RPATH "@executable_path/../Frameworks")
	set(CMAKE_BUILD_RPATH "${CMAKE_BINARY_DIR}/core")
	set(CMAKE_INSTALL_RPATH_USE_LINK_PATH FALSE)
else()
	set(CMAKE_INSTALL_RPATH "${CMAKE_INSTALL_PREFIX}/${VEYON_LIB_DIR}")
	set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)
endif()


include(cmake/CPackDefinitions.cmake)


# make sub-directories
add_subdirectory(core)
if(NOT WITH_CORE_ONLY)
	add_subdirectory(server)
	add_subdirectory(service)
	add_subdirectory(master)
	add_subdirectory(configurator)
	add_subdirectory(cli)
	add_subdirectory(worker)
	if(VEYON_BUILD_APPLE)
		if(EXISTS "${CMAKE_SOURCE_DIR}/3rdparty/macvnc/CMakeLists.txt")
			# only the library is needed, neither the standalone macVNC application nor its install rules
			add_subdirectory(3rdparty/macvnc EXCLUDE_FROM_ALL)
			# macvnc keeps a CGDisplayStream code path for macOS 12 which is only chosen at
			# runtime there; the API is obsoleted in the macOS 15 SDK, so compile these
			# targets for the oldest system they support
			foreach(_macvnc_target macvnc_lib macVNC)
				target_compile_options(${_macvnc_target} PRIVATE "-mmacosx-version-min=12.0")
			endforeach()
		else()
			message(WARNING "3rdparty/macvnc is missing - skipping macOS VNC helper library")
		endif()
	endif()
	add_subdirectory(plugins)
	add_subdirectory(tests)
	add_subdirectory(translations)
endif()
if(WITH_ADDONS)
	add_subdirectory(addons)
endif()
if(VEYON_BUILD_APPLE AND NOT WITH_CORE_ONLY)
	# has to be the last directory as its install rules complete and sign the application bundles
	add_subdirectory(macos)
endif()

#
# add Windows installer related targets
#
if(WIN32)
	include(WindowsInstaller)
endif()

#
# package generation
#
include(CPack)



#
# display configuration information
#

message("\n"
	"Veyon build summary\n"
	"--------------------\n"
	"* Version                     : ${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}.${VERSION_BUILD} (${VERSION_STRING})\n"
	"* Install prefix              : ${CMAKE_INSTALL_PREFIX}\n"
	"* Library directory           : ${CMAKE_INSTALL_PREFIX}/${VEYON_LIB_DIR}\n"
	"* Plugin directory            : ${CMAKE_INSTALL_PREFIX}/${VEYON_INSTALL_PLUGIN_DIR}\n"
	"* Build type                  : ${CMAKE_BUILD_TYPE}\n"
	"* Build platform              : ${CMAKE_SYSTEM_PROCESSOR}\n"
	"* Compile flags               : ${CMAKE_C_FLAGS} (CXX: ${CMAKE_CXX_FLAGS})\n"
	"* Link-time optimization      : ${WITH_LTO}\n"
	"* Stack protection            : ${WITH_STACK_PROTECTION}\n"
	"* Use precompiled headers     : ${WITH_PCH}\n"
	"* Use unity build             : ${WITH_UNITY_BUILD}\n"
	)

if(VEYON_BUILD_ANDROID)
	include(AndroidDeployQt)
	set(CMAKE_ANDROID_DIR "${CMAKE_SOURCE_DIR}/android")
	set(_CMAKE_ANDROID_DIR "${CMAKE_ANDROID_DIR}")
	set(ANDROID_INSTALL_DIR "${CMAKE_BINARY_DIR}/install")
	set(ANDROID_EXTRA_PLUGINS ${ANDROID_INSTALL_DIR}/${VEYON_LIB_DIR}/veyon/ ${QT_DIR}/lib/qca-qt5/crypto)
	file(GLOB ANDROID_EXTRA_LIBS ${ANDROID_INSTALL_DIR}/${VEYON_LIB_DIR}/*.so)
	list(APPEND ANDROID_EXTRA_LIBS "${ANDROID_SYSROOT_GENERIC}/libc++_shared.so")
	list(APPEND ANDROID_EXTRA_LIBS "${QT_DIR}/lib/libldap.so"
		"${QT_DIR}/lib/liblber.so"
		"${QT_DIR}/lib/libsasl2.so")
	androiddeployqt("veyon-master" "${ANDROID_ADDITIONAL_FIND_ROOT_PATH};${CMAKE_BINARY_DIR}/core")
	set_target_properties(create-apk-veyon-master PROPERTIES ANDROID_APK_DIR "${CMAKE_ANDROID_DIR}")

	add_custom_target(prepare-apk
		COMMAND rm -rf ${ANDROID_INSTALL_DIR}
		COMMAND cd ${CMAKE_BINARY_DIR}/core && make DESTDIR=${ANDROID_INSTALL_DIR} install
		COMMAND cd ${CMAKE_BINARY_DIR}/plugins && make DESTDIR=${ANDROID_INSTALL_DIR} install
		)

	add_dependencies(create-apk-veyon-master prepare-apk)
endif()
