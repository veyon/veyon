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
# the VNC server and client are built from 3rdparty/libvncserver with only the features Veyon needs, so
# security fixes of LibVNCServer/LibVNCClient don't depend on the libraries of the system or toolchain
option(WITH_BUNDLED_LIBVNC "Build with bundled LibVNCServer/Client" ON)
option(WITH_ULTRAVNC "Build the components based on the bundled UltraVNC sources (Windows only)" ON)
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
include(CMakePushCheckState)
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
	set(VERSION_PATCH 99)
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
	if(NOT IOS)
		set(VEYON_BUILD_MACOS 1)
	endif()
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

# PKI enrollment server of veyon-service on the CA host (06-pki.md §6, WP11d, WP11h): built always,
# on QHttpServer where it has the HTTP limits of QHttpServerConfiguration (Qt HttpServer >= 6.11 of
# the Qt in use), otherwise on the minimal HTTP/1.1 transport of its own (Qt 5.15, Qt 6 < 6.11)
set(VEYON_PKI_SERVER_HAS_QHTTPSERVER OFF)
if(WITH_QT6)
	# as a component of the Qt found above (never a module of another Qt installation)
	find_package(Qt6 OPTIONAL_COMPONENTS HttpServer)
	if(TARGET Qt6::HttpServer AND Qt6HttpServer_VERSION VERSION_GREATER_EQUAL 6.11 AND
		Qt6HttpServer_VERSION VERSION_EQUAL Qt6Core_VERSION)
		set(VEYON_PKI_SERVER_HAS_QHTTPSERVER ON)
	endif()
endif()
if(VEYON_PKI_SERVER_HAS_QHTTPSERVER)
	message(STATUS "PKI enrollment server: QHttpServer")
else()
	message(STATUS "PKI enrollment server: minimal HTTP transport (no Qt HttpServer >= 6.11)")
endif()

# Master TLS runs through the socket transport hooks of libvncclient (rfbClientSetSocketOps(),
# 05-tls.md §4). A system LibVNCClient without them is replaced by the bundled one, while the
# server part may still come from the system.
set(VEYON_BUNDLED_LIBVNCSERVER ${WITH_BUNDLED_LIBVNC})
set(VEYON_BUNDLED_LIBVNCCLIENT ${WITH_BUNDLED_LIBVNC})
if(NOT WITH_BUNDLED_LIBVNC)
	find_package(LibVNCServer 0.9.14)
	find_package(LibVNCClient 0.9.14)
	if(NOT LibVNCServer_FOUND)
		message(FATAL_ERROR "LibVNCServer not found – provide development packages or configure with -DWITH_BUNDLED_LIBVNC=ON")
	endif()
	if(LibVNCClient_FOUND)
		cmake_push_check_state(RESET)
		set(CMAKE_REQUIRED_INCLUDES ${LibVNCClient_INCLUDE_DIRS})
		set(CMAKE_REQUIRED_LIBRARIES ${LibVNCClient_LIBRARIES})
		check_symbol_exists(rfbClientSetSocketOps "rfb/rfbclient.h" LIBVNCCLIENT_HAVE_SOCKET_OPS)
		cmake_pop_check_state()
	endif()
	if(NOT LIBVNCCLIENT_HAVE_SOCKET_OPS)
		message(STATUS "System LibVNCClient missing or without rfbClientSetSocketOps() (needed for TLS) – building the bundled LibVNCClient; "
			"packagers can apply 3rdparty/patches/libvncserver-0.9.15-socket-ops.patch to the system LibVNCServer instead (see 3rdparty/patches/README.md)")
		set(VEYON_BUNDLED_LIBVNCCLIENT ON)
	endif()
endif()

if(VEYON_BUNDLED_LIBVNCCLIENT)
	set(libvncserver_SOURCE_DIR ${CMAKE_SOURCE_DIR}/3rdparty/libvncserver)
	set(libvncserver_BINARY_DIR ${CMAKE_BINARY_DIR}/3rdparty/libvncserver)
	if(NOT EXISTS ${libvncserver_SOURCE_DIR}/CMakeLists.txt)
		message(FATAL_ERROR "The bundled LibVNCServer sources are missing in ${libvncserver_SOURCE_DIR}: run "
			"\"git submodule update --init 3rdparty/libvncserver\" or use LibVNCServer/LibVNCClient libraries of the "
			"system (-DWITH_BUNDLED_LIBVNC=OFF; the LibVNCClient needs rfbClientSetSocketOps(), see 3rdparty/patches/README.md)")
	endif()

	file(STRINGS ${libvncserver_SOURCE_DIR}/include/rfb/rfbclient.h LIBVNCCLIENT_SOCKET_OPS_DECLARATION REGEX "rfbClientSetSocketOps")
	if(NOT LIBVNCCLIENT_SOCKET_OPS_DECLARATION)
		message(FATAL_ERROR "Bundled LibVNCClient lacks rfbClientSetSocketOps() – update the 3rdparty/libvncserver submodule")
	endif()

	message("Checking for LibVNCServer/LibVNCClient dependencies")
	find_package(ZLIB REQUIRED)
	if(VEYON_BUNDLED_LIBVNCSERVER)
		find_package(PNG REQUIRED)
	endif()
	find_package(JPEG REQUIRED)
	find_package(LZO REQUIRED)
	set(CMAKE_THREAD_PREFER_PTHREAD TRUE)
	find_package(Threads REQUIRED)

	message("Configuring bundled LibVNCServer/LibVNCClient at ${libvncserver_SOURCE_DIR}")
	# the options below are meant for the libvncserver subproject only; keep Veyon's own WITH_TESTS
	set(VEYON_SAVED_WITH_TESTS ${WITH_TESTS})
	set(WITH_LIBVNCSERVER ${VEYON_BUNDLED_LIBVNCSERVER})
	set(WITH_EXAMPLES OFF)
	set(WITH_FFMPEG OFF)
	set(WITH_GCRYPT OFF)
	set(WITH_GNUTLS OFF)
	set(WITH_GTK OFF)
	set(WITH_LIBSSHTUNNEL OFF)
	# Veyon only speaks plain RFB to its VNC servers and its own TLS to masters: no TLS, crypto backend
	# (VNC authentication uses the built-in DES) or websockets of LibVNCServer/LibVNCClient
	set(WITH_OPENSSL OFF)
	set(WITH_WEBSOCKETS OFF)
	set(WITH_QT OFF)
	set(WITH_SASL OFF)
	set(WITH_SDL OFF)
	set(WITH_SYSTEMD OFF)
	set(WITH_TESTS OFF)
	set(WITH_TIGHTVNC_FILETRANSFER OFF)
	set(WITH_XCB OFF)
	set(LIBVNCSERVER_INSTALL OFF)

	# static libraries linked into veyon-core (client) and the VNC server plugins (server) without
	# exporting their symbols (see core/CMakeLists.txt): never confused with a system LibVNCServer of the
	# same SONAME (which a package would otherwise also claim to provide), and only the code Veyon uses
	# is linked
	set(VEYON_SAVED_BUILD_SHARED_LIBS ${BUILD_SHARED_LIBS})
	set(BUILD_SHARED_LIBS OFF)
	if(WIN32)
		# LibVNCServer uses the ANSI variants of the Windows API
		remove_definitions(-DUNICODE -D_UNICODE)
	endif()

	# EXCLUDE_FROM_ALL: only what Veyon links is built (e.g. not LibVNCServer's target copying
	# compile_commands.json into the source tree)
	add_subdirectory(${libvncserver_SOURCE_DIR} ${libvncserver_BINARY_DIR} EXCLUDE_FROM_ALL)
	set(WITH_TESTS ${VEYON_SAVED_WITH_TESTS})
	set(BUILD_SHARED_LIBS ${VEYON_SAVED_BUILD_SHARED_LIBS})
	if(WIN32)
		add_definitions(-DUNICODE -D_UNICODE)
	endif()

	set(LIBVNC_BUNDLED_TARGETS vncclient)
	if(VEYON_BUNDLED_LIBVNCSERVER)
		list(APPEND LIBVNC_BUNDLED_TARGETS vncserver)
	endif()

	set(LIBVNC_BUNDLED_INCLUDE_DIRS
		${libvncserver_SOURCE_DIR}/src/common
		${libvncserver_SOURCE_DIR}/include
		${libvncserver_BINARY_DIR}/include)

	foreach(_libvnc_target ${LIBVNC_BUNDLED_TARGETS})
		set_default_target_properties(${_libvnc_target})
		set_property(TARGET ${_libvnc_target} PROPERTY PUBLIC_HEADER)
		set_target_properties(${_libvnc_target} PROPERTIES
			POSITION_INDEPENDENT_CODE ON
			C_VISIBILITY_PRESET hidden)
		# third-party code: its warnings (some only with optimization or other compilers, warning options
		# above which Clang doesn't know) are no errors
		target_compile_options(${_libvnc_target} PRIVATE "-Wno-error;$<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-unknown-warning-option>")
		# hardening as for Veyon's own code, whose definitions below don't reach this subdirectory
		if(NOT VEYON_DEBUG AND NOT CMAKE_C_FLAGS MATCHES "FORTIFY_SOURCE")
			target_compile_definitions(${_libvnc_target} PRIVATE _FORTIFY_SOURCE=2)
		endif()
	endforeach()
	# veyon-core and tests (and with the bundled LibVNCServer also the VNC server plugins)
	set(VEYON_LIBVNCCLIENT_INCLUDE_DIRS ${LIBVNC_BUNDLED_INCLUDE_DIRS})

	target_compile_options(vncclient PRIVATE "-Wno-unused-function;-Wno-unused-variable;-Wno-deprecated-declarations")
	if(VEYON_BUNDLED_LIBVNCSERVER)
		target_compile_options(vncserver PRIVATE "-Wno-deprecated-declarations;-Wno-unused-function;-Wno-unused-variable;-Wno-unused-but-set-variable;-Wno-discarded-qualifiers;-Wno-unused-result;-Wno-restrict;-Wno-switch;-Wno-maybe-uninitialized")
		target_include_directories(vncclient PUBLIC ${LIBVNC_BUNDLED_INCLUDE_DIRS})
		target_include_directories(vncserver PUBLIC ${LIBVNC_BUNDLED_INCLUDE_DIRS})
	else()
		# the system LibVNCServer must be compiled against its own headers: the bundled ones are
		# only used where the bundled LibVNCClient is (veyon-core and tests, VEYON_LIBVNCCLIENT_INCLUDE_DIRS)
		target_include_directories(vncclient PRIVATE ${LIBVNC_BUNDLED_INCLUDE_DIRS})
	endif()

	if(VEYON_BUNDLED_LIBVNCSERVER)
		foreach(_libvnc_target ${LIBVNC_BUNDLED_TARGETS})
			# the headers of a LibVNCServer installed in the system or toolchain prefix (package manager,
			# MinGW sysroot) must never be used with these libraries
			target_include_directories(${_libvnc_target} BEFORE PUBLIC ${LIBVNC_BUNDLED_INCLUDE_DIRS})
		endforeach()
	endif()
endif()

# find required libraries
find_package(OpenSSL REQUIRED)

# find Linux-specific packages
if(VEYON_BUILD_LINUX)
	include(XdgInstall)

	if(NOT SYSTEMD_SERVICE_INSTALL_DIR)
		set(SYSTEMD_SERVICE_INSTALL_DIR /lib/systemd/system)
	endif()
	if(NOT SYSCTL_INSTALL_DIR)
		set(SYSCTL_INSTALL_DIR /usr/lib/sysctl.d)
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
set(CMAKE_INSTALL_RPATH "${CMAKE_INSTALL_PREFIX}/${VEYON_LIB_DIR}")
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)


include(cmake/CPackDefinitions.cmake)


# make sub-directories
add_subdirectory(crypto)
add_subdirectory(core)
if(NOT WITH_CORE_ONLY)
	add_subdirectory(server)
	add_subdirectory(service)
	add_subdirectory(master)
	add_subdirectory(configurator)
	add_subdirectory(cli)
	add_subdirectory(worker)
	add_subdirectory(helpers)
	add_subdirectory(plugins)
	add_subdirectory(tests)
	add_subdirectory(translations)
endif()
if(WITH_ADDONS)
	add_subdirectory(addons)
endif()

# capability boundary (06-pki.md §1): certificate issuance (veyon-crypto-authority) and the CA-host
# authority (veyon-pki-authority) must only be reachable from the binaries listed here:
# veyon-service (enrollment server on the CA host in 4.12), veyon-pki (standalone authority service,
# 5.0), pki-authority (plugin with the CA commands and pages of veyon-cli/veyon-configurator,
# loaded in these components only, WP11f), their unit tests and the issue-log fuzzer.
include(CheckCapabilityBoundary)
set(VEYON_PKI_AUTHORITY_CONSUMERS veyon-service veyon-pki pki-authority PkiAuthorityTest pkiissuelog
	veyon-pki-server PkiEnrollmentServerTest PkiEnrollmentClientServerTest pkienrollmenthttprequest
	pkienrollmenttoken pkirequeststore PkiAuthorityCommandsTest PkiAuthorityUiTest)
set(VEYON_CAPABILITY_BOUNDARY_REQUIRED_TARGETS veyon-crypto veyon-core)
if(NOT WITH_CORE_ONLY)
	list(APPEND VEYON_CAPABILITY_BOUNDARY_REQUIRED_TARGETS veyon-master veyon-server veyon-worker veyon-service)
endif()
veyon_check_capability_boundary(LIBRARY veyon-crypto-authority
	ALLOWED ${VEYON_PKI_AUTHORITY_CONSUMERS} VeyonCryptoPkiTest
	REQUIRED ${VEYON_CAPABILITY_BOUNDARY_REQUIRED_TARGETS})
veyon_check_capability_boundary(LIBRARY veyon-pki-authority
	ALLOWED ${VEYON_PKI_AUTHORITY_CONSUMERS}
	REQUIRED ${VEYON_CAPABILITY_BOUNDARY_REQUIRED_TARGETS})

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
	"* UltraVNC (Windows only)     : ${WITH_ULTRAVNC}\n"
	)

if(VEYON_BUILD_ANDROID)
	include(AndroidDeployQt)
	set(CMAKE_ANDROID_DIR "${CMAKE_SOURCE_DIR}/android")
	set(_CMAKE_ANDROID_DIR "${CMAKE_ANDROID_DIR}")
	set(ANDROID_INSTALL_DIR "${CMAKE_BINARY_DIR}/install")
	set(ANDROID_EXTRA_PLUGINS ${ANDROID_INSTALL_DIR}/${VEYON_LIB_DIR}/veyon/)
	file(GLOB ANDROID_EXTRA_LIBS ${ANDROID_INSTALL_DIR}/${VEYON_LIB_DIR}/*.so)
	list(APPEND ANDROID_EXTRA_LIBS "${ANDROID_SYSROOT_GENERIC}/libc++_shared.so")
	list(APPEND ANDROID_EXTRA_LIBS "${QT_DIR}/lib/libldap.so"
		"${QT_DIR}/lib/liblber.so"
		"${QT_DIR}/lib/libsasl2.so")
	androiddeployqt("veyon-master" "${ANDROID_ADDITIONAL_FIND_ROOT_PATH};${CMAKE_BINARY_DIR}/crypto;${CMAKE_BINARY_DIR}/core")
	set_target_properties(create-apk-veyon-master PROPERTIES ANDROID_APK_DIR "${CMAKE_ANDROID_DIR}")

	add_custom_target(prepare-apk
		COMMAND rm -rf ${ANDROID_INSTALL_DIR}
		COMMAND cd ${CMAKE_BINARY_DIR}/crypto && make DESTDIR=${ANDROID_INSTALL_DIR} install
		COMMAND cd ${CMAKE_BINARY_DIR}/core && make DESTDIR=${ANDROID_INSTALL_DIR} install
		COMMAND cd ${CMAKE_BINARY_DIR}/plugins && make DESTDIR=${ANDROID_INSTALL_DIR} install
		)

	add_dependencies(create-apk-veyon-master prepare-apk)
endif()
