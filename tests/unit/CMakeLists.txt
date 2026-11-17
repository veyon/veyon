if(WITH_TESTS)

	#
	# Platform-independent unit tests (not guarded by VEYON_BUILD_LINUX)
	#
	add_executable(ConnectionLimiterTest
		core/ConnectionLimiterTest.cpp
	)
	set_default_target_properties(ConnectionLimiterTest)

	target_link_libraries(ConnectionLimiterTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		Qt${QT_MAJOR_VERSION}::Network
		veyon-core
	)

	add_test(NAME ConnectionLimiterTest COMMAND ConnectionLimiterTest)

	#
	# TextMessageSanitizerTest: HTML allowlist and link scheme checks (QtCore only)
	#
	add_executable(TextMessageSanitizerTest
		core/TextMessageSanitizerTest.cpp
		${CMAKE_SOURCE_DIR}/plugins/textmessage/TextMessageSanitizer.cpp
	)
	set_default_target_properties(TextMessageSanitizerTest)

	target_include_directories(TextMessageSanitizerTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/textmessage)

	target_link_libraries(TextMessageSanitizerTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
	)

	add_test(NAME TextMessageSanitizerTest COMMAND TextMessageSanitizerTest)

endif()

if(WITH_TESTS AND VEYON_BUILD_LINUX)

	find_package(X11 REQUIRED)

	#
	# LinuxKeyboardMappingTest: tests keysym → linux keycode mapping tables
	# and UTF-8 → linux keycode conversion.
	#
	add_executable(LinuxKeyboardMappingTest
		LinuxKeyboardMappingTest.cpp
		${CMAKE_SOURCE_DIR}/plugins/platform/linux/LinuxKeyboardInput.cpp
		${CMAKE_SOURCE_DIR}/3rdparty/libfakekey/src/libfakekey.c
	)

	target_include_directories(LinuxKeyboardMappingTest PRIVATE
		${CMAKE_SOURCE_DIR}/plugins/platform/linux
		${CMAKE_SOURCE_DIR}/3rdparty/libfakekey
		${CMAKE_SOURCE_DIR}/core/src
		${CMAKE_SOURCE_DIR}/core/src/Configuration
	)

	target_link_libraries(LinuxKeyboardMappingTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
		${X11_LIBRARIES}
		${X11_XTest_LIB}
	)

	add_test(NAME LinuxKeyboardMappingTest COMMAND LinuxKeyboardMappingTest)

	#
	# PipeWireVncServerTest: tests BGRx→RGB conversion, damage rect clamping,
	# and portal session token/path generation.
	#
	add_executable(PipeWireVncServerTest
		PipeWireVncServerTest.cpp
	)

	target_link_libraries(PipeWireVncServerTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
	)

	add_test(NAME PipeWireVncServerTest COMMAND PipeWireVncServerTest)

	#
	# PortalPointerMappingTest: VNC framebuffer positions to the coordinate space of a portal stream
	#
	add_executable(PortalPointerMappingTest
		PortalPointerMappingTest.cpp
	)

	target_include_directories(PortalPointerMappingTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/vncserver/pipewire)

	target_link_libraries(PortalPointerMappingTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
	)

	add_test(NAME PortalPointerMappingTest COMMAND PortalPointerMappingTest)

	#
	# PortalInputDispatcherTest, PortalSessionTest: input order of the PipeWire VNC server's portal
	# session against fake portal services; only on a private session bus (dbus-run-session), never
	# on the desktop's bus
	#
	find_program(DBUS_RUN_SESSION_EXECUTABLE dbus-run-session)
	if(TARGET pipewire-vnc-server AND DBUS_RUN_SESSION_EXECUTABLE)
		if(WITH_QT6)
			find_package(Qt6 COMPONENTS DBus REQUIRED)
		else()
			find_package(Qt5DBus REQUIRED)
		endif()

		set(PIPEWIRE_VNC_SOURCE_DIR ${CMAKE_SOURCE_DIR}/plugins/vncserver/pipewire)

		add_executable(PortalInputDispatcherTest
			PortalInputDispatcherTest.cpp
			${PIPEWIRE_VNC_SOURCE_DIR}/PortalInputDispatcher.cpp
		)

		target_include_directories(PortalInputDispatcherTest PRIVATE ${PIPEWIRE_VNC_SOURCE_DIR})

		target_link_libraries(PortalInputDispatcherTest PRIVATE
			Qt${QT_MAJOR_VERSION}::Test
			Qt${QT_MAJOR_VERSION}::Core
			Qt${QT_MAJOR_VERSION}::DBus
			veyon-core
		)

		add_test(NAME PortalInputDispatcherTest
			COMMAND ${DBUS_RUN_SESSION_EXECUTABLE} -- $<TARGET_FILE:PortalInputDispatcherTest>)
		set_tests_properties(PortalInputDispatcherTest PROPERTIES
			ENVIRONMENT VEYON_TEST_PRIVATE_SESSION_BUS=1
			TIMEOUT 60)

		set(PORTAL_DBUS_INTERFACE_SOURCES)
		qt_add_dbus_interface(PORTAL_DBUS_INTERFACE_SOURCES
			${PIPEWIRE_VNC_SOURCE_DIR}/dbus/org.freedesktop.portal.RemoteDesktop.xml
			OrgFreedesktopPortalRemoteDesktop
		)
		qt_add_dbus_interface(PORTAL_DBUS_INTERFACE_SOURCES
			${PIPEWIRE_VNC_SOURCE_DIR}/dbus/org.freedesktop.portal.ScreenCast.xml
			OrgFreedesktopPortalScreenCast
		)
		qt_add_dbus_interface(PORTAL_DBUS_INTERFACE_SOURCES
			${PIPEWIRE_VNC_SOURCE_DIR}/dbus/org.freedesktop.portal.Request.xml
			OrgFreedesktopPortalRequest
		)
		qt_add_dbus_interface(PORTAL_DBUS_INTERFACE_SOURCES
			${PIPEWIRE_VNC_SOURCE_DIR}/dbus/org.freedesktop.portal.Session.xml
			OrgFreedesktopPortalSession
		)

		add_executable(PortalSessionTest
			PortalSessionTest.cpp
			${PIPEWIRE_VNC_SOURCE_DIR}/PortalInputDispatcher.cpp
			${PIPEWIRE_VNC_SOURCE_DIR}/PortalSession.cpp
			${PORTAL_DBUS_INTERFACE_SOURCES}
		)

		target_include_directories(PortalSessionTest PRIVATE
			${PIPEWIRE_VNC_SOURCE_DIR}
			${CMAKE_CURRENT_BINARY_DIR}
		)

		target_link_libraries(PortalSessionTest PRIVATE
			Qt${QT_MAJOR_VERSION}::Test
			Qt${QT_MAJOR_VERSION}::Core
			Qt${QT_MAJOR_VERSION}::DBus
			Qt${QT_MAJOR_VERSION}::Gui
			veyon-core
		)

		# a bus which starts the fake portal on demand (D-Bus activation) instead of the system's portal
		set(PORTAL_SESSION_TEST_BUS_DIR ${CMAKE_CURRENT_BINARY_DIR}/PortalSessionTestBus)
		file(GENERATE OUTPUT ${PORTAL_SESSION_TEST_BUS_DIR}/services/org.freedesktop.portal.Desktop.service
			CONTENT "[D-BUS Service]\nName=org.freedesktop.portal.Desktop\nExec=$<TARGET_FILE:PortalSessionTest> --fake-portal\n")
		file(WRITE ${PORTAL_SESSION_TEST_BUS_DIR}/session.conf
"<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN\"
 \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">
<busconfig>
	<type>session</type>
	<listen>unix:tmpdir=/tmp</listen>
	<auth>EXTERNAL</auth>
	<servicedir>${PORTAL_SESSION_TEST_BUS_DIR}/services</servicedir>
	<policy context=\"default\">
		<allow send_destination=\"*\" eavesdrop=\"true\"/>
		<allow eavesdrop=\"true\"/>
		<allow own=\"*\"/>
	</policy>
</busconfig>
")

		add_test(NAME PortalSessionTest
			COMMAND ${DBUS_RUN_SESSION_EXECUTABLE} --config-file=${PORTAL_SESSION_TEST_BUS_DIR}/session.conf
				-- $<TARGET_FILE:PortalSessionTest>)
		set_tests_properties(PortalSessionTest PROPERTIES
			ENVIRONMENT "VEYON_TEST_PRIVATE_SESSION_BUS=1;QT_QPA_PLATFORM=offscreen"
			TIMEOUT 60)

		# the same with a portal the bus can't start (no .service file), only the test's own instance
		file(WRITE ${PORTAL_SESSION_TEST_BUS_DIR}/session-without-activation.conf
"<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN\"
 \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">
<busconfig>
	<type>session</type>
	<listen>unix:tmpdir=/tmp</listen>
	<auth>EXTERNAL</auth>
	<policy context=\"default\">
		<allow send_destination=\"*\" eavesdrop=\"true\"/>
		<allow eavesdrop=\"true\"/>
		<allow own=\"*\"/>
	</policy>
</busconfig>
")

		add_test(NAME PortalSessionTestWithoutActivation
			COMMAND ${DBUS_RUN_SESSION_EXECUTABLE} --config-file=${PORTAL_SESSION_TEST_BUS_DIR}/session-without-activation.conf
				-- $<TARGET_FILE:PortalSessionTest>)
		set_tests_properties(PortalSessionTestWithoutActivation PROPERTIES
			ENVIRONMENT "VEYON_TEST_PRIVATE_SESSION_BUS=1;VEYON_TEST_WITHOUT_PORTAL_ACTIVATION=1;QT_QPA_PLATFORM=offscreen"
			TIMEOUT 60)
	endif()

	add_executable(VncProtocolRobustnessTest
		VncProtocolRobustnessTest.cpp
	)

	target_link_libraries(VncProtocolRobustnessTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)

	add_test(NAME VncProtocolRobustnessTest COMMAND VncProtocolRobustnessTest)

	add_executable(FilesystemSafeJoinTest
		core/FilesystemSafeJoinTest.cpp
	)

	target_link_libraries(FilesystemSafeJoinTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)

	add_test(NAME FilesystemSafeJoinTest COMMAND FilesystemSafeJoinTest)

	add_executable(VariantStreamTest
		core/VariantStreamTest.cpp
	)

	target_link_libraries(VariantStreamTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)

	add_test(NAME VariantStreamTest COMMAND VariantStreamTest)

	# redaction of sensitive feature arguments in logs, with the plugins of the build tree
	add_executable(FeatureMessageRedactionTest
		core/FeatureMessageRedactionTest.cpp
	)

	add_dependencies(FeatureMessageRedactionTest linux-platform usersessioncontrol demo remoteaccess filetransfer)

	target_link_libraries(FeatureMessageRedactionTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Widgets
		veyon-core
	)

	add_test(NAME FeatureMessageRedactionTest COMMAND FeatureMessageRedactionTest)
	set_tests_properties(FeatureMessageRedactionTest PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

	# debug output of the WebAPI plugin never contains the session token or credentials
	if(WITH_WEBAPI)
		add_executable(WebApiLogRedactionTest
			core/WebApiLogRedactionTest.cpp
		)

		target_include_directories(WebApiLogRedactionTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/webapi)

		target_link_libraries(WebApiLogRedactionTest PRIVATE
			Qt${QT_MAJOR_VERSION}::Test
			Qt${QT_MAJOR_VERSION}::Concurrent
			veyon-core
		)

		add_test(NAME WebApiLogRedactionTest COMMAND WebApiLogRedactionTest)
	endif()

	#
	# UserIdentificationCacheTest: server-side cache and request collection of the IdentifyUser feature
	#
	add_executable(UserIdentificationCacheTest
		core/UserIdentificationCacheTest.cpp
	)

	target_link_libraries(UserIdentificationCacheTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)

	add_test(NAME UserIdentificationCacheTest COMMAND UserIdentificationCacheTest)

	#
	# FileCollectTest: grouping values and output files of FileCollect
	#
	if(TARGET filetransfer)
		add_executable(FileCollectTest
			FileCollectTest.cpp
		)

		add_dependencies(FileCollectTest linux-platform)

		target_include_directories(FileCollectTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/filetransfer)

		target_link_libraries(FileCollectTest PRIVATE
			Qt${QT_MAJOR_VERSION}::Test
			Qt${QT_MAJOR_VERSION}::Core
			veyon-core
			filetransfer
		)

		add_test(NAME FileCollectTest COMMAND FileCollectTest)
	endif()

	#
	# LinuxUserProcessTest: programs started by LinuxCoreFunctions::runProgramAsUser() outlive
	# the starting process without being killed by SIGPIPE
	#
	if(WITH_QT6)
		find_package(Qt6 COMPONENTS DBus REQUIRED)
	else()
		find_package(Qt5DBus REQUIRED)
	endif()

	add_executable(LinuxUserProcessTest
		LinuxUserProcessTest.cpp
	)

	target_include_directories(LinuxUserProcessTest PRIVATE
		${CMAKE_SOURCE_DIR}/plugins/platform/linux
		$<TARGET_PROPERTY:linux-platform,INCLUDE_DIRECTORIES>
	)

	target_compile_definitions(LinuxUserProcessTest PRIVATE
		$<TARGET_PROPERTY:linux-platform,COMPILE_DEFINITIONS>
	)

	target_link_libraries(LinuxUserProcessTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		Qt${QT_MAJOR_VERSION}::DBus
		veyon-core
		linux-platform
	)

	add_test(NAME LinuxUserProcessTest COMMAND LinuxUserProcessTest)
	set_tests_properties(LinuxUserProcessTest PROPERTIES TIMEOUT 60)

	#
	# LinuxUserFunctionsTest: user environment (HOME etc.) from the password database
	#
	add_executable(LinuxUserFunctionsTest
		LinuxUserFunctionsTest.cpp
	)

	target_include_directories(LinuxUserFunctionsTest PRIVATE
		${CMAKE_SOURCE_DIR}/plugins/platform/linux
		$<TARGET_PROPERTY:linux-platform,INCLUDE_DIRECTORIES>
	)

	target_compile_definitions(LinuxUserFunctionsTest PRIVATE
		$<TARGET_PROPERTY:linux-platform,COMPILE_DEFINITIONS>
	)

	target_link_libraries(LinuxUserFunctionsTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		Qt${QT_MAJOR_VERSION}::DBus
		veyon-core
		linux-platform
	)

	add_test(NAME LinuxUserFunctionsTest COMMAND LinuxUserFunctionsTest)

	#
	# DesktopServicesFeatureTest: website URLs handled by the worker after serialization
	#
	if(TARGET desktopservices)
		add_executable(DesktopServicesFeatureTest
			DesktopServicesFeatureTest.cpp
		)

		add_dependencies(DesktopServicesFeatureTest linux-platform)

		target_include_directories(DesktopServicesFeatureTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/desktopservices)

		target_link_libraries(DesktopServicesFeatureTest PRIVATE
			Qt${QT_MAJOR_VERSION}::Test
			Qt${QT_MAJOR_VERSION}::Gui
			veyon-core
			desktopservices
		)

		add_test(NAME DesktopServicesFeatureTest COMMAND DesktopServicesFeatureTest)
		set_tests_properties(DesktopServicesFeatureTest PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
	endif()

	# PluginLoadingTest: plugins with unresolved symbols (e.g. built for an older Veyon version) are
	# refused at load time and logged. Linux only: on Windows a DLL with an undefined symbol does not link.
	# Plugins built for another Veyon version or without build version are refused before instantiation.
	include(BuildVeyonPlugin)

	add_library(valid-test-plugin MODULE plugin-loading/ValidTestPlugin.cpp)
	target_compile_definitions(valid-test-plugin PRIVATE TEST_PLUGIN_NAME="valid")
	target_link_libraries(valid-test-plugin PRIVATE Qt${QT_MAJOR_VERSION}::Core)
	add_veyon_plugin_build_version(valid-test-plugin)

	# no set_default_target_properties(): it links with -no-undefined
	add_library(incompatible-test-plugin MODULE plugin-loading/IncompatibleTestPlugin.cpp)
	target_link_libraries(incompatible-test-plugin PRIVATE Qt${QT_MAJOR_VERSION}::Core)
	target_link_options(incompatible-test-plugin PRIVATE "-Wl,--allow-shlib-undefined" "-Wl,-z,lazy")
	add_veyon_plugin_build_version(incompatible-test-plugin)

	# like a plugin built for the previous or next patch release
	math(EXPR OTHER_VERSION_PATCH "${VERSION_PATCH} + 1")
	add_library(other-version-test-plugin MODULE plugin-loading/ValidTestPlugin.cpp)
	target_compile_definitions(other-version-test-plugin PRIVATE TEST_PLUGIN_NAME="other-version")
	target_link_libraries(other-version-test-plugin PRIVATE Qt${QT_MAJOR_VERSION}::Core)
	add_veyon_plugin_build_version(other-version-test-plugin
		VERSION "${VERSION_MAJOR}.${VERSION_MINOR}.${OTHER_VERSION_PATCH}")

	# like a plugin built for a Veyon version without build version check
	add_library(unversioned-test-plugin MODULE plugin-loading/ValidTestPlugin.cpp)
	target_compile_definitions(unversioned-test-plugin PRIVATE TEST_PLUGIN_NAME="unversioned")
	target_link_libraries(unversioned-test-plugin PRIVATE Qt${QT_MAJOR_VERSION}::Core)

	add_executable(PluginLoadingTest PluginLoadingTest.cpp)
	set_default_target_properties(PluginLoadingTest)
	add_dependencies(PluginLoadingTest
		valid-test-plugin incompatible-test-plugin other-version-test-plugin unversioned-test-plugin)
	target_compile_definitions(PluginLoadingTest PRIVATE
		VALID_TEST_PLUGIN_FILE_PATH="$<TARGET_FILE:valid-test-plugin>"
		INCOMPATIBLE_TEST_PLUGIN_FILE_PATH="$<TARGET_FILE:incompatible-test-plugin>"
		OTHER_VERSION_TEST_PLUGIN_FILE_PATH="$<TARGET_FILE:other-version-test-plugin>"
		OTHER_VERSION_TEST_PLUGIN_VERSION="${VERSION_MAJOR}.${VERSION_MINOR}.${OTHER_VERSION_PATCH}"
		UNVERSIONED_TEST_PLUGIN_FILE_PATH="$<TARGET_FILE:unversioned-test-plugin>"
		NON_PLUGIN_LIBRARY_FILE_PATH="$<TARGET_FILE:veyon-core>")
	target_link_libraries(PluginLoadingTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)
	add_test(NAME PluginLoadingTest COMMAND PluginLoadingTest)

	#
	# AuthenticationLimiterTest: backoff and concurrency limits of the service's D-Bus method Authenticate
	#
	add_executable(AuthenticationLimiterTest
		AuthenticationLimiterTest.cpp
		${CMAKE_SOURCE_DIR}/plugins/platform/linux/AuthenticationLimiter.cpp
	)

	target_include_directories(AuthenticationLimiterTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/platform/linux)

	# std::thread: glibc < 2.34 (RHEL 8) has pthread in a library of its own
	find_package(Threads REQUIRED)
	target_link_libraries(AuthenticationLimiterTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		Threads::Threads
	)

	add_test(NAME AuthenticationLimiterTest COMMAND AuthenticationLimiterTest)

	# IpcServerTest: local IPC endpoints with real Unix domain sockets (peer credentials,
	# socket/directory modes, one connection per endpoint)
	add_executable(IpcServerTest
		IpcServerTest.cpp
	)
	set_default_target_properties(IpcServerTest)

	target_link_libraries(IpcServerTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		Qt${QT_MAJOR_VERSION}::Network
		veyon-core
	)

	add_test(NAME IpcServerTest COMMAND IpcServerTest)

	# IpcWorkerChannelTest: server ⇄ worker channel with a real child process (02-ipc.md §6a)
	add_executable(IpcWorkerChannelTest
		IpcWorkerChannelTest.cpp
	)
	set_default_target_properties(IpcWorkerChannelTest)

	target_link_libraries(IpcWorkerChannelTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		Qt${QT_MAJOR_VERSION}::Network
		veyon-core
	)

	add_test(NAME IpcWorkerChannelTest COMMAND IpcWorkerChannelTest)

	# ProcessHardeningTest: non-dumpable server/worker processes (02-ipc.md §1a, §8.12)
	add_executable(ProcessHardeningTest
		ProcessHardeningTest.cpp
	)
	set_default_target_properties(ProcessHardeningTest)

	target_link_libraries(ProcessHardeningTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)

	add_test(NAME ProcessHardeningTest COMMAND ProcessHardeningTest)

endif()

# platform-independent tests
add_subdirectory(core)
