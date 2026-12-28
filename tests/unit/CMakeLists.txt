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

	#
	# FileCollectTest: grouping values and output files of FileCollect (hidden
	# directories differ per platform)
	#
	if(TARGET filetransfer)
		add_executable(FileCollectTest
			FileCollectTest.cpp
		)

		target_include_directories(FileCollectTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/filetransfer)
		if(VEYON_BUILD_WINDOWS)
			# the plugin exports only its plugin instance otherwise (MinGW, test builds only)
			set_property(TARGET filetransfer APPEND PROPERTY LINK_OPTIONS -Wl,--export-all-symbols)
		endif()

		target_link_libraries(FileCollectTest PRIVATE
			Qt${QT_MAJOR_VERSION}::Test
			Qt${QT_MAJOR_VERSION}::Core
			veyon-core
			filetransfer
		)

		add_test(NAME FileCollectTest COMMAND FileCollectTest)
		if(VEYON_BUILD_WINDOWS)
			# filetransfer.dll is not next to the test executable
			set_tests_properties(FileCollectTest PROPERTIES
				ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:filetransfer>")
		endif()
	endif()

endif()

if(WITH_TESTS AND VEYON_BUILD_LINUX)

	find_package(X11 REQUIRED)

	#
	# LinuxKeyboardMappingTest: tests keysym → linux keycode mapping tables
	# and UTF-8 → linux keycode conversion.
	#
	add_executable(LinuxKeyboardMappingTest
		LinuxKeyboardMappingTest.cpp
	)

	target_include_directories(LinuxKeyboardMappingTest PRIVATE ${CMAKE_SOURCE_DIR}/3rdparty/libfakekey)

	target_link_libraries(LinuxKeyboardMappingTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
		${X11_LIBRARIES}
		${X11_XTest_LIB}
	)

	add_test(NAME LinuxKeyboardMappingTest COMMAND LinuxKeyboardMappingTest)

	#
	# LinuxSessionControlTest: logout/reboot/power-off requests to logind, ConsoleKit and the desktop
	# session managers with injected D-Bus calls, plus the real session bus calls against fake services.
	# The latter only run on a private session bus (dbus-run-session), never on the desktop's bus.
	#
	if(WITH_QT6)
		find_package(Qt6 COMPONENTS DBus REQUIRED)
	else()
		find_package(Qt5DBus REQUIRED)
	endif()

	add_executable(LinuxSessionControlTest
		LinuxSessionControlTest.cpp
	)
	set_default_target_properties(LinuxSessionControlTest)

	target_link_libraries(LinuxSessionControlTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		Qt${QT_MAJOR_VERSION}::DBus
		veyon-core
	)

	find_program(DBUS_RUN_SESSION_EXECUTABLE dbus-run-session)
	if(DBUS_RUN_SESSION_EXECUTABLE)
		add_test(NAME LinuxSessionControlTest
			COMMAND ${DBUS_RUN_SESSION_EXECUTABLE} -- $<TARGET_FILE:LinuxSessionControlTest>)
		set_tests_properties(LinuxSessionControlTest PROPERTIES
			ENVIRONMENT VEYON_TEST_PRIVATE_SESSION_BUS=1
			TIMEOUT 60)
	else()
		add_test(NAME LinuxSessionControlTest COMMAND LinuxSessionControlTest)
	endif()

	#
	# PipeWireVncServerTest: portal session token/path generation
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

	add_executable(VncProtocolRobustnessTest
		VncProtocolRobustnessTest.cpp
	)

	target_link_libraries(VncProtocolRobustnessTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)

	add_test(NAME VncProtocolRobustnessTest COMMAND VncProtocolRobustnessTest)

	add_executable(PathsSafeJoinTest
		core/PathsSafeJoinTest.cpp
	)

	target_link_libraries(PathsSafeJoinTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)

	add_test(NAME PathsSafeJoinTest COMMAND PathsSafeJoinTest)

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
	# waits for the frame deadline in real time
	set_tests_properties(IpcServerTest PROPERTIES TIMEOUT 180)

	# LinuxServerHostKeyPolicyTest: TLS host key decision for session servers (T-PROC-02)
	add_executable(LinuxServerHostKeyPolicyTest
		LinuxServerHostKeyPolicyTest.cpp
	)
	set_default_target_properties(LinuxServerHostKeyPolicyTest)

	target_link_libraries(LinuxServerHostKeyPolicyTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)

	add_test(NAME LinuxServerHostKeyPolicyTest COMMAND LinuxServerHostKeyPolicyTest)

	# LinuxSessionEnvironmentTest: no toolkit or XDG configuration of the session user in a root server
	# (02-ipc.md §1a.8, security review S1)
	add_executable(LinuxSessionEnvironmentTest
		LinuxSessionEnvironmentTest.cpp
	)
	set_default_target_properties(LinuxSessionEnvironmentTest)
	target_link_libraries(LinuxSessionEnvironmentTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)
	add_test(NAME LinuxSessionEnvironmentTest COMMAND LinuxSessionEnvironmentTest)

	# TlsHostKeyIpcTest: GetTlsHostKey from the service's SecretStore and certificate file to the
	# session server's TLS listener through a real endpoint (02-ipc.md §6, 05-tls.md §2)
	add_executable(TlsHostKeyIpcTest
		TlsHostKeyIpcTest.cpp
		core/TlsTestHostCredentials.h
		core/PkiTestCertificates.h
	)
	set_default_target_properties(TlsHostKeyIpcTest)

	target_include_directories(TlsHostKeyIpcTest PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}/core
	)
	target_compile_definitions(TlsHostKeyIpcTest PRIVATE OPENSSL_API_COMPAT=10101)

	target_link_libraries(TlsHostKeyIpcTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Network
		veyon-core
		OpenSSL::Crypto
	)

	add_test(NAME TlsHostKeyIpcTest COMMAND TlsHostKeyIpcTest)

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

	# UnixSecretStorageTest: SecretStore backend of the Linux platform layer (03-secretstore-config.md §2, §6)
	add_executable(UnixSecretStorageTest
		UnixSecretStorageTest.cpp
	)
	set_default_target_properties(UnixSecretStorageTest)

	target_link_libraries(UnixSecretStorageTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)

	add_test(NAME UnixSecretStorageTest COMMAND UnixSecretStorageTest)

	if(WITH_QT6)
		find_package(Qt6 COMPONENTS DBus REQUIRED)
	else()
		find_package(Qt5DBus REQUIRED)
	endif()

	# LinuxServiceAuthenticationTest: Logon authentication of the session server through the
	# service IPC with the real platform layer and ServiceDataManager (02-ipc.md §6b)
	add_executable(LinuxServiceAuthenticationTest
		LinuxServiceAuthenticationTest.cpp
	)
	set_default_target_properties(LinuxServiceAuthenticationTest)
	target_link_libraries(LinuxServiceAuthenticationTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		Qt${QT_MAJOR_VERSION}::DBus
		Qt${QT_MAJOR_VERSION}::Network
		veyon-core
	)
	add_test(NAME LinuxServiceAuthenticationTest COMMAND LinuxServiceAuthenticationTest)

	# SecretPropertyPluginsTest: the secret property rows the real plugins of the build tree declare
	# match their properties (03-secretstore-config.md §3a)
	add_executable(SecretPropertyPluginsTest SecretPropertyPluginsTest.cpp)
	set_default_target_properties(SecretPropertyPluginsTest)
	add_dependencies(SecretPropertyPluginsTest external-vnc-server)
	if(TARGET ldap)
		add_dependencies(SecretPropertyPluginsTest ldap)
		target_compile_definitions(SecretPropertyPluginsTest PRIVATE VEYON_TEST_WITH_LDAP_PLUGIN)
	endif()
	target_link_libraries(SecretPropertyPluginsTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)
	add_test(NAME SecretPropertyPluginsTest COMMAND SecretPropertyPluginsTest)

	# UnixLogFileDirectoryTest: log file directories of root and unprivileged processes (WP23)
	add_executable(UnixLogFileDirectoryTest
		UnixLogFileDirectoryTest.cpp
	)
	set_default_target_properties(UnixLogFileDirectoryTest)
	target_link_libraries(UnixLogFileDirectoryTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)
	add_test(NAME UnixLogFileDirectoryTest COMMAND UnixLogFileDirectoryTest)

	# LinuxUserProcessTest: programs started by CoreFunctions::runProgramAsUser() on Linux outlive the
	# starting process without being killed by SIGPIPE and inherit no descriptors; processes for
	# another user never run with other credentials
	add_executable(LinuxUserProcessTest
		LinuxUserProcessTest.cpp
	)
	set_default_target_properties(LinuxUserProcessTest)
	target_link_libraries(LinuxUserProcessTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		Qt${QT_MAJOR_VERSION}::DBus
		veyon-core
	)
	add_test(NAME LinuxUserProcessTest COMMAND LinuxUserProcessTest)
	set_tests_properties(LinuxUserProcessTest PROPERTIES TIMEOUT 60)

	# InputBlockHelperTest: veyon-input-helper only serves processes started by the service, through
	# inherited descriptors, and releases the devices when its parent is gone
	add_executable(InputBlockHelperTest
		InputBlockHelperTest.cpp
	)
	set_default_target_properties(InputBlockHelperTest)
	target_link_libraries(InputBlockHelperTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)
	add_dependencies(InputBlockHelperTest veyon-input-helper-test)
	add_test(NAME InputBlockHelperTest COMMAND InputBlockHelperTest)
	set_tests_properties(InputBlockHelperTest PROPERTIES
		TIMEOUT 120
		ENVIRONMENT "VEYON_INPUT_HELPER_TEST_BINARY=$<TARGET_FILE:veyon-input-helper-test>")

	# LinuxUserAccountsTest: user environment (HOME etc.) of servers from the password database
	# (LinuxUserAccounts::setUserEnvironment())
	add_executable(LinuxUserAccountsTest
		LinuxUserAccountsTest.cpp
	)
	set_default_target_properties(LinuxUserAccountsTest)
	target_link_libraries(LinuxUserAccountsTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		Qt${QT_MAJOR_VERSION}::DBus
		veyon-core
	)
	add_test(NAME LinuxUserAccountsTest COMMAND LinuxUserAccountsTest)

	# DesktopServicesFeatureTest: website URLs handled by the worker after serialization
	if(TARGET desktopservices)
		add_executable(DesktopServicesFeatureTest
			DesktopServicesFeatureTest.cpp
		)
		set_default_target_properties(DesktopServicesFeatureTest)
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

	# LoggerTest: Logger with the Linux platform layer in child processes (unprivileged user, root
	# in a private mount namespace with a tmpfs on /var/log; WP23)
	add_executable(LoggerTest
		LoggerTest.cpp
	)
	set_default_target_properties(LoggerTest)
	target_link_libraries(LoggerTest PRIVATE
		Qt${QT_MAJOR_VERSION}::Test
		Qt${QT_MAJOR_VERSION}::Core
		veyon-core
	)
	add_test(NAME LoggerTest COMMAND LoggerTest)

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

	# veyon-capture-helper (02-ipc.md §1a.5): stdin credentials line and supervision, and the real
	# helper started from a non-dumpable process (loopback only, VNC password, dumpable helper)
	if(TARGET veyon-capture-helper)
		set(CAPTURE_HELPER_SOURCE_DIR ${CMAKE_SOURCE_DIR}/plugins/vncserver/pipewire)

		add_executable(CaptureHelperCredentialsTest
			CaptureHelperCredentialsTest.cpp
			${CAPTURE_HELPER_SOURCE_DIR}/CaptureHelperCredentials.cpp
		)
		set_default_target_properties(CaptureHelperCredentialsTest)
		target_include_directories(CaptureHelperCredentialsTest PRIVATE ${CAPTURE_HELPER_SOURCE_DIR})
		target_link_libraries(CaptureHelperCredentialsTest PRIVATE
			Qt${QT_MAJOR_VERSION}::Test
			Qt${QT_MAJOR_VERSION}::Core
			veyon-core
		)
		add_test(NAME CaptureHelperCredentialsTest COMMAND CaptureHelperCredentialsTest)

		add_executable(CaptureHelperCoreTest CaptureHelperCoreTest.cpp)
		set_default_target_properties(CaptureHelperCoreTest)
		target_link_libraries(CaptureHelperCoreTest PRIVATE
			Qt${QT_MAJOR_VERSION}::Test
			Qt${QT_MAJOR_VERSION}::Core
			veyon-core
		)
		add_test(NAME CaptureHelperCoreTest
			COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-with-private-log-directory.sh $<TARGET_FILE:CaptureHelperCoreTest>)
		set_tests_properties(CaptureHelperCoreTest PROPERTIES SKIP_RETURN_CODE 77)

		add_executable(CaptureHelperProcessTest
			CaptureHelperProcessTest.cpp
			${CAPTURE_HELPER_SOURCE_DIR}/CaptureHelperCredentials.cpp
			${CAPTURE_HELPER_SOURCE_DIR}/CaptureHelperProcess.cpp
		)
		set_default_target_properties(CaptureHelperProcessTest)
		target_include_directories(CaptureHelperProcessTest PRIVATE ${CAPTURE_HELPER_SOURCE_DIR})
		target_compile_definitions(CaptureHelperProcessTest PRIVATE
			CAPTURE_HELPER_FILE_PATH="$<TARGET_FILE:veyon-capture-helper>")
		add_dependencies(CaptureHelperProcessTest veyon-capture-helper pipewire-vnc-server)
		target_link_libraries(CaptureHelperProcessTest PRIVATE
			Qt${QT_MAJOR_VERSION}::Test
			Qt${QT_MAJOR_VERSION}::Core
			Qt${QT_MAJOR_VERSION}::Network
			veyon-core
		)
		add_test(NAME CaptureHelperProcessTest COMMAND CaptureHelperProcessTest)

		# PipeWire frame validation and copy of the helper; SPA headers only, no PipeWire runtime
		add_executable(PipeWireFrameTest
			PipeWireFrameTest.cpp
			${CAPTURE_HELPER_SOURCE_DIR}/PipeWireFrame.cpp
		)
		set_default_target_properties(PipeWireFrameTest)
		target_include_directories(PipeWireFrameTest PRIVATE ${CAPTURE_HELPER_SOURCE_DIR} ${Spa_INCLUDE_DIR})
		target_link_libraries(PipeWireFrameTest PRIVATE
			Qt${QT_MAJOR_VERSION}::Test
			Qt${QT_MAJOR_VERSION}::Core
		)
		add_test(NAME PipeWireFrameTest COMMAND PipeWireFrameTest)

		# input order of PortalSession and PortalInputDispatcher against fake portal services; only on
		# a private session bus (dbus-run-session), never on the desktop's bus
		if(DBUS_RUN_SESSION_EXECUTABLE)
			add_executable(PortalInputDispatcherTest
				PortalInputDispatcherTest.cpp
				${CAPTURE_HELPER_SOURCE_DIR}/PortalInputDispatcher.cpp
			)
			set_default_target_properties(PortalInputDispatcherTest)
			target_include_directories(PortalInputDispatcherTest PRIVATE ${CAPTURE_HELPER_SOURCE_DIR})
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
				${CAPTURE_HELPER_SOURCE_DIR}/dbus/org.freedesktop.portal.Request.xml
				OrgFreedesktopPortalRequest
			)

			add_executable(PortalSessionTest
				PortalSessionTest.cpp
				${CAPTURE_HELPER_SOURCE_DIR}/PortalInputDispatcher.cpp
				${CAPTURE_HELPER_SOURCE_DIR}/PortalSession.cpp
				${CAPTURE_HELPER_SOURCE_DIR}/PortalSessionRestarter.cpp
				${CAPTURE_HELPER_SOURCE_DIR}/PipeWireVncConfiguration.cpp
				${PORTAL_DBUS_INTERFACE_SOURCES}
			)
			set_default_target_properties(PortalSessionTest)
			target_include_directories(PortalSessionTest PRIVATE
				${CAPTURE_HELPER_SOURCE_DIR}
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
	endif()

endif()

if(WITH_TESTS AND VEYON_BUILD_MACOS)

	# MacOSCoreFunctionsTest, MacOSFilesystemFunctionsTest, MacOSServerLauncherTest: the macOS platform layer
	# against the live system (unified logging, power assertions, window server, launchd, file system, session
	# server launch); a few cases need root and VEYON_TEST_ROOT=1 and are skipped otherwise
	foreach(MACOS_PLATFORM_TEST MacOSCoreFunctionsTest MacOSFilesystemFunctionsTest MacOSServerLauncherTest)
		add_executable(${MACOS_PLATFORM_TEST} ${MACOS_PLATFORM_TEST}.cpp)
		set_default_target_properties(${MACOS_PLATFORM_TEST})
		target_link_libraries(${MACOS_PLATFORM_TEST} PRIVATE
			Qt${QT_MAJOR_VERSION}::Test
			Qt${QT_MAJOR_VERSION}::Core
			Qt${QT_MAJOR_VERSION}::Gui
			Qt${QT_MAJOR_VERSION}::Widgets
			veyon-core
			"-framework ApplicationServices"
			"-framework CoreFoundation"
			"-framework IOKit"
			"-framework Security"
		)
		add_test(NAME ${MACOS_PLATFORM_TEST} COMMAND ${MACOS_PLATFORM_TEST})
	endforeach()

	# windows, presentation options and the menu bar need the window server
	# a hanging case fails after a minute with its name instead of running into the timeout of the whole test
	set_tests_properties(MacOSCoreFunctionsTest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=cocoa;QTEST_FUNCTION_TIMEOUT=60000" TIMEOUT 900)

endif()

# platform-independent tests
add_subdirectory(core)
