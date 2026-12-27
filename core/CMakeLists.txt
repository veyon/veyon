include(WindowsBuildHelpers)

set(veyoncore_SOURCES
	src/AboutDialog.cpp
	src/AboutDialog.h
	src/AboutDialog.ui
	src/AccessControlDirectoryQueries.cpp
	src/AccessControlDirectoryQueries.h
	src/AccessControlGracePeriod.cpp
	src/AccessControlGracePeriod.h
	src/AccessControlProvider.cpp
	src/AccessControlProvider.h
	src/AccessControlRule.cpp
	src/AccessControlRule.h
	src/AuthenticationCredentials.cpp
	src/AuthenticationCredentials.h
	src/AuthenticationProxy.h
	src/BuiltinFeatures.cpp
	src/BuiltinFeatures.h
	src/CommandLineDispatcher.cpp
	src/CommandLineDispatcher.h
	src/CommandLineIO.cpp
	src/CommandLineIO.h
	src/CommandLinePluginInterface.h
	src/Computer.cpp
	src/Computer.h
	src/ComputerController.cpp
	src/ComputerController.h
	src/ComputerListModel.cpp
	src/ComputerListModel.h
	src/ConfigurationManager.cpp
	src/ConfigurationManager.h
	src/ConfigurationPage.cpp
	src/ConfigurationPage.h
	src/ConfigurationPagePluginInterface.h
	src/ConnectionLimiter.cpp
	src/ConnectionLimiter.h
	src/CryptoCore.cpp
	src/CryptoCore.h
	src/d3des.c
	src/d3des.h
	src/DesktopAccessDialog.cpp
	src/DesktopAccessDialog.h
	src/DirectoryBrokerClient.cpp
	src/DirectoryBrokerClient.h
	src/DirectoryBrokerConnectionClient.cpp
	src/DirectoryBrokerConnectionClient.h
	src/DirectoryBrokerFeaturePlugin.cpp
	src/DirectoryBrokerFeaturePlugin.h
	src/DirectoryBrokerIpcClient.cpp
	src/DirectoryBrokerIpcClient.h
	src/DirectoryBrokerLimits.h
	src/DirectoryBrokerMessage.cpp
	src/DirectoryBrokerMessage.h
	src/DirectoryBrokerPendingRequests.cpp
	src/DirectoryBrokerPendingRequests.h
	src/DirectoryBrokerProtocol.h
	src/DirectoryBrokerRequestQueue.cpp
	src/DirectoryBrokerRequestQueue.h
	src/DirectoryBrokerRateLimiter.h
	src/DirectoryBrokerService.cpp
	src/DirectoryBrokerService.h
	src/EnumHelper.h
	src/Feature.h
	src/FeatureManager.cpp
	src/FeatureManager.h
	src/FeatureMessage.cpp
	src/FeatureMessage.h
	src/FeatureProviderInterface.h
	src/FeatureWorkerManager.cpp
	src/FeatureWorkerManager.h
	src/Paths.cpp
	src/Paths.h
	src/FilesystemBrowser.cpp
	src/FilesystemBrowser.h
	src/HashList.h
	src/HostAddress.cpp
	src/HostAddress.h
	src/IpcChannel.cpp
	src/IpcChannel.h
	src/IpcClient.cpp
	src/IpcClient.h
	src/IpcConnection.cpp
	src/IpcConnection.h
	src/IpcEndpointCredentials.cpp
	src/IpcEndpointCredentials.h
	src/IpcMessage.cpp
	src/IpcMessage.h
	src/IpcProtocol.h
	src/IpcServer.cpp
	src/IpcServer.h
	src/IpcServerPlatform.h
	src/KeyboardShortcutTrapper.h
	src/LocalCredentialsVerifier.cpp
	src/LocalCredentialsVerifier.h
	src/Lockable.h
	src/LockingPointer.h
	src/LockWidget.cpp
	src/LockWidget.h
	src/Logger.cpp
	src/Logger.h
	src/MessageContext.h
	src/MonitoringMode.cpp
	src/MonitoringMode.h
	src/DirectoryObject.cpp
	src/DirectoryObject.h
	src/ObjectDirectory.cpp
	src/ObjectDirectory.h
	src/ObjectDirectoryManager.cpp
	src/ObjectDirectoryManager.h
	src/ObjectDirectoryPluginInterface.h
	src/DirectoryObjectModel.h
	src/ObjectManager.h
	src/PasswordDialog.cpp
	src/PasswordDialog.h
	src/PasswordDialog.ui
	src/Plugin.h
	src/PluginInterface.h
	src/PluginManager.cpp
	src/PluginManager.h
	src/PrecompiledHeader.h
	src/ProcessHardening.h
	src/ProcessHelper.cpp
	src/ProcessHelper.h
	src/RemoteObjectDirectory.cpp
	src/RemoteObjectDirectory.h
	src/RemoteUserGroupsBackend.cpp
	src/RemoteUserGroupsBackend.h
	src/RfbVeyonAuth.h
	src/Screenshot.cpp
	src/Screenshot.h
	src/SecretExport.cpp
	src/SecretExport.h
	src/SecretInputOutput.cpp
	src/SecretInputOutput.h
	src/SecretStore.cpp
	src/SecretStore.h
	src/ServiceController.cpp
	src/ServiceController.h
	src/ServiceIpcHandlerInterface.h
	src/SniffClassifier.cpp
	src/SniffClassifier.h
	src/SniffedConnection.cpp
	src/SniffedConnection.h
	src/SocketDevice.h
	src/StandardInputReader.cpp
	src/StandardInputReader.h
	src/StandardInputReaderPlatform.h
	src/SystemTrayIcon.cpp
	src/SystemTrayIcon.h
	src/TlsDefaultHostCertificate.cpp
	src/TlsDefaultHostCertificate.h
	src/TlsHostCredentialInstaller.cpp
	src/TlsHostCredentialInstaller.h
	src/TlsHostCredentials.cpp
	src/TlsHostCredentials.h
	src/TlsServerPolicy.cpp
	src/TlsServerPolicy.h
	src/TlsSniffingServer.cpp
	src/TlsSniffingServer.h
	src/Toast.cpp
	src/Toast.h
	src/ToolButton.cpp
	src/ToolButton.h
	src/TranslationLoader.cpp
	src/TranslationLoader.h
	src/UserGroupsBackendInterface.h
	src/UserGroupsBackendManager.cpp
	src/UserGroupsBackendManager.h
	src/VariantArrayMessage.cpp
	src/VariantArrayMessage.h
	src/VariantStream.cpp
	src/VariantStream.h
	src/VeyonConfiguration.cpp
	src/VeyonConfiguration.h
	src/VeyonConfigurationProperties.h
	src/ComputerConnection.cpp
	src/ComputerConnection.h
	src/VeyonCore.cpp
	src/VeyonCore.h
	src/VeyonMasterInterface.h
	src/VeyonServerInterface.h
	src/VeyonServiceController.cpp
	src/VeyonServiceController.h
	src/VeyonWorkerInterface.h
	src/VncClientProtocol.cpp
	src/VncClientProtocol.h
	src/VncClientTransport.cpp
	src/VncClientTransport.h
	src/VncConnection.cpp
	src/VncConnection.h
	src/VncConnectionConfiguration.h
	src/VncEvents.cpp
	src/VncEvents.h
	src/VncFeatureMessageEvent.cpp
	src/VncFeatureMessageEvent.h
	src/VncServerClient.h
	src/VncServerPluginInterface.h
	src/VncServerProtocol.cpp
	src/VncServerProtocol.h
	src/VncServerSocket.cpp
	src/VncServerSocket.h
	src/VncView.cpp
	src/VncView.h
	src/VncViewWidget.cpp
	src/VncViewWidget.h
	src/Configuration/JsonStore.cpp
	src/Configuration/JsonStore.h
	src/Configuration/LegacySecretMigration.cpp
	src/Configuration/LegacySecretMigration.h
	src/Configuration/LocalStore.cpp
	src/Configuration/LocalStore.h
	src/Configuration/Object.cpp
	src/Configuration/Object.h
	src/Configuration/Password.cpp
	src/Configuration/Password.h
	src/Configuration/Property.cpp
	src/Configuration/Property.h
	src/Configuration/Proxy.cpp
	src/Configuration/Proxy.h
	src/Configuration/SecretField.cpp
	src/Configuration/SecretField.h
	src/Configuration/SecretProperty.h
	src/Configuration/SecretPropertyRegistry.cpp
	src/Configuration/SecretPropertyRegistry.h
	src/Configuration/SecretReference.cpp
	src/Configuration/SecretReference.h
	src/Configuration/Store.h
	src/Configuration/UiMapping.cpp
	src/Configuration/UiMapping.h
	src/pki/ConnectionSecurityExtension.h
	src/pki/PkiEnrollmentClient.cpp
	src/pki/PkiEnrollmentClient.h
	src/pki/PkiEnrollmentClientState.cpp
	src/pki/PkiEnrollmentClientState.h
	src/pki/PkiEnrollmentHttpClient.cpp
	src/pki/PkiEnrollmentHttpClient.h
	src/pki/PkiEnrollmentProtocol.cpp
	src/pki/PkiEnrollmentProtocol.h
	src/pki/PkiPublicApi.h
	src/pki/TlsClientPolicy.cpp
	src/pki/TlsClientPolicy.h
	src/pki/TlsConfiguration.cpp
	src/pki/TlsConfiguration.h
	src/pki/TlsError.cpp
	src/pki/TlsEphemeralCredentials.cpp
	src/pki/TlsEphemeralCredentials.h
	src/pki/TlsError.h
	src/pki/TlsPeerVerifier.cpp
	src/pki/TlsPeerVerifier.h
	src/pki/TlsPinCollector.cpp
	src/pki/TlsPinCollector.h
	src/pki/TlsVerificationProbe.cpp
	src/pki/TlsVerificationProbe.h
	src/pki/TrustBundle.cpp
	src/pki/TrustBundle.h
	)

# platform parts of core classes (Qt layout, e.g. IpcServer.cpp + IpcServerUnix.cpp / IpcServerWindows.cpp)
if(VEYON_BUILD_WINDOWS)
	list(APPEND veyoncore_SOURCES
		src/IpcConnectionWindows.cpp
		src/IpcServerWindows.cpp
		src/LoggerWindows.cpp
		src/ProcessHardeningWindows.cpp
		src/StandardInputReaderWindows.cpp
		src/TlsDefaultHostCertificateWindows.cpp
		src/TlsHostCredentialsWindows.cpp
		src/VncClientTransportWindows.cpp
		)
else()
	list(APPEND veyoncore_SOURCES
		src/IpcConnectionUnix.cpp
		src/IpcServerUnix.cpp
		src/LoggerUnix.cpp
		src/ProcessHardeningUnix.cpp
		src/StandardInputReaderUnix.cpp
		src/TlsDefaultHostCertificateUnix.cpp
		src/TlsHostCredentialsUnix.cpp
		src/VncClientTransportUnix.cpp
		)
endif()

# platform layer (formerly the platform plugins, WP25): exactly one implementation per build
set(platform_shared_SOURCES
	src/platform/AuthenticationLimiter.cpp
	src/platform/AuthenticationLimiter.h
	src/platform/IpcAuthenticationRequest.cpp
	src/platform/IpcAuthenticationRequest.h
	src/platform/LogonHelper.cpp
	src/platform/LogonHelper.h
	src/platform/PersistentLogonCredentials.cpp
	src/platform/PersistentLogonCredentials.h
	src/platform/SessionFunctions.cpp
	src/platform/SessionManager.cpp
	src/platform/SessionManager.h
	src/platform/ServiceDataManager.cpp
	src/platform/ServiceDataManager.h
	src/platform/ServiceIpcCommandHandler.cpp
	src/platform/ServiceIpcCommandHandler.h
	)

# shared by the Unix platforms (Linux, macOS)
set(platform_unix_SOURCES
	src/platform/UnixLogFileDirectory.cpp
	src/platform/UnixLogFileDirectory.h
	src/platform/UnixSecretStorage.cpp
	src/platform/UnixSecretStorage.h
	)

if(VEYON_BUILD_WINDOWS)
	# keyboard input for the user logon (keysym mapping) and SSPI-based user authentication are
	# based on bundled UltraVNC sources
	if(WITH_ULTRAVNC)
		set(platform_windows_ultravnc_SOURCES
			${ultravnc_DIR}/winvnc/winvnc/vnckeymap.cpp
			${ultravnc_DIR}/addon/ms-logon/authSSP/authSSP.cpp
			${ultravnc_DIR}/addon/ms-logon/authSSP/GenClientServerContext.cpp
			)
		set(platform_windows_input_SOURCES
			src/platform/windows/DesktopInputController.cpp
			src/platform/windows/DesktopInputController.h
			)
	endif()
	set(platform_SOURCES
		${platform_shared_SOURCES}
		src/platform/windows/SasEventListener.cpp
		src/platform/windows/SasEventListener.h
		src/platform/windows/CoreFunctionsWindows.cpp
		src/platform/windows/WindowsDeviceFunctions.cpp
		src/platform/windows/WindowsDeviceFunctions.h
		src/platform/windows/FilesystemFunctionsWindows.cpp
		src/platform/windows/InputDeviceFunctionsWindows.cpp
		src/platform/windows/WindowsInterception.cpp
		src/platform/windows/WindowsInterception.h
		src/platform/windows/WindowsOnScreenKeyboard.cpp
		src/platform/windows/WindowsOnScreenKeyboard.h
		src/platform/windows/WindowsProcesses.cpp
		src/platform/windows/WindowsProcesses.h
		src/platform/windows/WindowsSecurity.cpp
		src/platform/windows/WindowsSecurity.h
		src/platform/windows/WindowsKeyboardShortcutTrapper.cpp
		src/platform/windows/WindowsKeyboardShortcutTrapper.h
		src/platform/windows/WindowsLogFileDirectory.cpp
		src/platform/windows/WindowsLogFileDirectory.h
		src/platform/windows/NetworkFunctionsWindows.cpp
		src/platform/windows/WindowsPlatformConfiguration.cpp
		src/platform/windows/WindowsPlatformConfiguration.h
		src/platform/windows/PlatformWindows.cpp
		src/platform/windows/SecretStoreWindows.cpp
		src/platform/windows/WindowsSecretStorage.cpp
		src/platform/windows/WindowsSecretStorage.h
		src/platform/windows/WindowsTrustedDirectory.cpp
		src/platform/windows/WindowsTrustedDirectory.h
		src/platform/windows/WindowsServerProcess.cpp
		src/platform/windows/WindowsServerProcess.h
		src/platform/windows/WindowsServiceControl.cpp
		src/platform/windows/WindowsServiceControl.h
		src/platform/windows/WindowsServiceCore.cpp
		src/platform/windows/WindowsServiceCore.h
		src/platform/windows/ServiceFunctionsWindows.cpp
		src/platform/windows/SessionFunctionsWindows.cpp
		src/platform/windows/WindowsInterferingWindows.cpp
		src/platform/windows/WindowsInterferingWindows.h
		src/platform/windows/WindowsSmartObjects.h
		src/platform/windows/WindowsStrings.cpp
		src/platform/windows/WindowsStrings.h
		src/platform/windows/UserFunctionsWindows.cpp
		src/platform/windows/WtsSessionManager.cpp
		src/platform/windows/WtsSessionManager.h
		src/platform/windows/XEventLog.cpp
		src/platform/windows/XEventLog.h
		${platform_windows_input_SOURCES}
		${platform_windows_ultravnc_SOURCES}
		)
elseif(VEYON_BUILD_LINUX)
	set(platform_SOURCES
		${platform_shared_SOURCES}
		${platform_unix_SOURCES}
		src/platform/linux/InputBlockHelper.cpp
		src/platform/linux/InputBlockHelper.h
		src/platform/linux/LinuxAuthHelperClient.cpp
		src/platform/linux/LinuxAuthHelperClient.h
		src/platform/linux/CoreFunctionsLinux.cpp
		src/platform/linux/LinuxDBusInterfaces.h
		src/platform/linux/LinuxDesktopIntegration.h
		src/platform/linux/FilesystemFunctionsLinux.cpp
		src/platform/linux/InputDeviceFunctionsLinux.cpp
		src/platform/linux/LinuxKeyboardInput.cpp
		src/platform/linux/LinuxKeyboardInput.h
		src/platform/linux/LinuxKeyboardShortcutTrapper.h
		src/platform/linux/NetworkFunctionsLinux.cpp
		src/platform/linux/LinuxPlatformConfiguration.cpp
		src/platform/linux/LinuxPlatformConfiguration.h
		src/platform/linux/PlatformLinux.cpp
		src/platform/linux/SecretStoreLinux.cpp
		src/platform/linux/LinuxServerHostKeyPolicy.cpp
		src/platform/linux/LinuxServerHostKeyPolicy.h
		src/platform/linux/LinuxServerProcess.cpp
		src/platform/linux/LinuxServerProcess.h
		src/platform/linux/LinuxServiceCore.cpp
		src/platform/linux/LinuxServiceCore.h
		src/platform/linux/ServiceFunctionsLinux.cpp
		src/platform/linux/LinuxSessionControl.cpp
		src/platform/linux/LinuxSessionControl.h
		src/platform/linux/LinuxSessionEnvironment.cpp
		src/platform/linux/LinuxSessionEnvironment.h
		src/platform/linux/LinuxSystemd.cpp
		src/platform/linux/LinuxSystemd.h
		src/platform/linux/LinuxLogind.cpp
		src/platform/linux/LinuxLogind.h
		src/platform/linux/LinuxProcesses.cpp
		src/platform/linux/LinuxProcesses.h
		src/platform/linux/SessionFunctionsLinux.cpp
		src/platform/linux/LinuxUserAccounts.cpp
		src/platform/linux/LinuxUserAccounts.h
		src/platform/linux/LinuxUserProcess.cpp
		src/platform/linux/LinuxUserProcess.h
		src/platform/linux/UserFunctionsLinux.cpp
		)
elseif(VEYON_BUILD_MACOS)
	set(platform_macos_native_SOURCES
		src/platform/macos/MacOSCoreNative.mm
		src/platform/macos/MacOSKeyboardShortcutTrapper.mm
		src/platform/macos/MacOSLaunchdNative.mm
		src/platform/macos/MacOSNetworkNative.mm
		src/platform/macos/MacOSUserNative.mm
		)
	set(platform_SOURCES
		${platform_shared_SOURCES}
		${platform_unix_SOURCES}
		${platform_macos_native_SOURCES}
		src/platform/macos/CoreFunctionsMacOS.cpp
		src/platform/macos/FilesystemFunctionsMacOS.cpp
		src/platform/macos/InputDeviceFunctionsMacOS.cpp
		src/platform/macos/MacOSCoreNative.h
		src/platform/macos/MacOSEventTap.cpp
		src/platform/macos/MacOSEventTap.h
		src/platform/macos/MacOSFileTrust.cpp
		src/platform/macos/MacOSFileTrust.h
		src/platform/macos/MacOSKeyboardShortcutTrapper.h
		src/platform/macos/MacOSLaunchd.cpp
		src/platform/macos/MacOSLaunchd.h
		src/platform/macos/MacOSNetworkNative.h
		src/platform/macos/MacOSPaths.cpp
		src/platform/macos/MacOSPaths.h
		src/platform/macos/MacOSProcesses.cpp
		src/platform/macos/MacOSProcesses.h
		src/platform/macos/MacOSServerLauncher.cpp
		src/platform/macos/MacOSServerLauncher.h
		src/platform/macos/MacOSServerProcess.cpp
		src/platform/macos/MacOSServerProcess.h
		src/platform/macos/MacOSServiceCore.cpp
		src/platform/macos/MacOSServiceCore.h
		src/platform/macos/MacOSSessionControl.cpp
		src/platform/macos/MacOSSessionControl.h
		src/platform/macos/MacOSSessions.cpp
		src/platform/macos/MacOSSessions.h
		src/platform/macos/MacOSUserNative.h
		src/platform/macos/NetworkFunctionsMacOS.cpp
		src/platform/macos/PlatformMacOS.cpp
		src/platform/macos/SecretStoreMacOS.cpp
		src/platform/macos/ServiceFunctionsMacOS.cpp
		src/platform/macos/SessionFunctionsMacOS.cpp
		src/platform/macos/UserFunctionsMacOS.cpp
		)
else()
	message(FATAL_ERROR "There is no platform layer for this platform (only Linux, macOS and Windows are supported)")
endif()
list(APPEND veyoncore_SOURCES src/platform/CoreFunctions.h src/platform/FilesystemFunctions.h src/platform/InputDeviceFunctions.h src/platform/NetworkFunctions.h src/platform/Platform.h src/platform/ServiceFunctions.h src/platform/SessionFunctions.h src/platform/UserFunctions.h ${platform_SOURCES})

configure_file(${CMAKE_CURRENT_SOURCE_DIR}/builddata.qrc.in ${CMAKE_CURRENT_BINARY_DIR}/builddata.qrc)
set(core_RESOURCES
	${CMAKE_CURRENT_SOURCE_DIR}/resources/core.qrc
	${CMAKE_CURRENT_BINARY_DIR}/builddata.qrc
	)

add_library(veyon-core SHARED ${veyoncore_SOURCES} ${core_RESOURCES} ${libvncclient_SOURCES})

# file-scope state of the terminal/console echo handling; on Windows <windows.h>
set_source_files_properties(src/SecretInputOutput.cpp PROPERTIES SKIP_UNITY_BUILD_INCLUSION TRUE)

if(VEYON_BUILD_WINDOWS)
	# includes <windows.h>, whose macros must not leak into other sources
	set_source_files_properties(src/PluginManager.cpp PROPERTIES SKIP_UNITY_BUILD_INCLUSION TRUE)
endif()

target_compile_definitions(veyon-core PRIVATE XK_KOREAN)

set_default_target_properties(veyon-core)

target_compile_options(veyon-core PRIVATE -Wno-parentheses)

target_include_directories(veyon-core PUBLIC
	${CMAKE_CURRENT_BINARY_DIR}
	${CMAKE_CURRENT_SOURCE_DIR}/src
	${CMAKE_CURRENT_BINARY_DIR}/src
	)

target_link_libraries(veyon-core PUBLIC
	Qt${QT_MAJOR_VERSION}::Concurrent
	Qt${QT_MAJOR_VERSION}::Gui
	Qt${QT_MAJOR_VERSION}::Network
	Qt${QT_MAJOR_VERSION}::Widgets
	veyon-crypto
	)

# dlopen()/dlsym() for the build version check of plugins (separate libdl before glibc 2.34)
target_link_libraries(veyon-core PRIVATE ${CMAKE_DL_LIBS})

if(WITH_TESTS)
	target_link_libraries(veyon-core PUBLIC Qt${QT_MAJOR_VERSION}::Test)
endif()

target_link_libraries(veyon-core PUBLIC OpenSSL::SSL)

# for veyon-core and everything using it (separate libpthread before glibc 2.34); it no longer comes
# along with a public LibVNCClient
set(CMAKE_THREAD_PREFER_PTHREAD TRUE)
find_package(Threads REQUIRED)
target_link_libraries(veyon-core PUBLIC Threads::Threads)

if(VEYON_BUNDLED_LIBVNCCLIENT)
	# static bundled client: linked in, its symbols are not exported
	target_link_libraries(veyon-core PRIVATE vncclient)
	target_include_directories(veyon-core BEFORE PRIVATE ${VEYON_LIBVNCCLIENT_INCLUDE_DIRS})
	# users of public headers with RFB protocol definitions (rfb/rfbproto.h, wire formats only) get the
	# ones of the LibVNCServer in use
	if(VEYON_BUNDLED_LIBVNCSERVER)
		target_include_directories(veyon-core BEFORE INTERFACE ${VEYON_LIBVNCCLIENT_INCLUDE_DIRS})
	else()
		target_include_directories(veyon-core INTERFACE ${LibVNCServer_INCLUDE_DIRS})
	endif()
	if(NOT APPLE)
		target_link_options(veyon-core PRIVATE "-Wl,--exclude-libs,$<TARGET_FILE_NAME:vncclient>")
	endif()
else()
	target_link_libraries(veyon-core PUBLIC LibVNC::LibVNCClient)
endif()
# rfbClientSetSocketOps(), checked by the top-level CMakeLists.txt (master TLS, 05-tls.md §4)
target_compile_definitions(veyon-core PRIVATE VEYON_HAVE_LIBVNC_SOCKET_OPS)

if(VEYON_BUILD_WINDOWS)
	# add Windows Socket library required by libvncclient
	target_link_libraries(veyon-core PRIVATE -lws2_32)
	set_target_properties(veyon-core PROPERTIES PREFIX "")
	add_windows_resources(veyon-core
		NAME VeyonCore
		DESCRIPTION "Veyon Core Library")
	if(NOT WITH_CORE_ONLY)
		install(TARGETS veyon-core RUNTIME DESTINATION ${VEYON_LIB_DIR})
	endif()
else()
	if(NOT WITH_CORE_ONLY)
		install(TARGETS veyon-core LIBRARY DESTINATION ${VEYON_LIB_DIR})
	endif()
endif()

if(VEYON_BUILD_WINDOWS)
	target_compile_definitions(veyon-core PUBLIC _WIN32_WINNT=0x0602)
endif()

# dependencies of the platform layer; its headers are public, also for add-ons (WP25)
target_include_directories(veyon-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/platform)

if(VEYON_BUILD_WINDOWS)
	set(QT_NO_PRIVATE_MODULE_WARNING ON)
	find_package(Qt6 REQUIRED COMPONENTS GuiPrivate)

	target_include_directories(veyon-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/windows)
	target_link_libraries(veyon-core PRIVATE
		Qt6::GuiPrivate
		-lwtsapi32 -lnetapi32 -luserenv -limm32 -lntdll -linterception -liphlpapi -lsetupapi -lsecur32 -lcrypt32)

	# e.g. MSVC-only pragmas in Windows headers
	target_compile_options(veyon-core PRIVATE -Wno-unknown-pragmas)
	set_source_files_properties(src/platform/windows/NetworkFunctionsWindows.cpp PROPERTIES
		SKIP_UNITY_BUILD_INCLUSION TRUE SKIP_PRECOMPILE_HEADERS TRUE)
	# winsock2.h and rfb/rfbclient.h must not end up in a unity batch with the shell API users
	set_source_files_properties(src/VncClientTransportWindows.cpp PROPERTIES SKIP_UNITY_BUILD_INCLUSION TRUE)
	# initguid.h changes how the Windows headers included after it in the same batch declare GUIDs
	# (e.g. FOLDERID_* of knownfolders.h)
	set_source_files_properties(src/platform/windows/WindowsDeviceFunctions.cpp PROPERTIES SKIP_UNITY_BUILD_INCLUSION TRUE)

	if(WITH_ULTRAVNC)
		# only for the sources using UltraVNC headers: e.g. its rfb/rfbproto.h would shadow the one of
		# libvncclient
		set_property(SOURCE
			${platform_windows_ultravnc_SOURCES}
			src/platform/windows/DesktopInputController.cpp
			src/platform/windows/UserFunctionsWindows.cpp
			APPEND PROPERTY INCLUDE_DIRECTORIES
			${ultravnc_DIR}/addon/ms-logon/authSSP
			${ultravnc_DIR}/winvnc/winvnc
			${ultravnc_DIR})
		target_compile_definitions(veyon-core PRIVATE ULTRAVNC_VEYON_SUPPORT VEYON_WITH_ULTRAVNC)
		# defines XK_KOREAN itself, which veyon-core defines for VncView.cpp
		set_property(SOURCE ${ultravnc_DIR}/winvnc/winvnc/vnckeymap.cpp APPEND PROPERTY COMPILE_OPTIONS -UXK_KOREAN)
		set_source_files_properties(${ultravnc_DIR}/winvnc/winvnc/vnckeymap.cpp PROPERTIES
			SKIP_PRECOMPILE_HEADERS TRUE SKIP_UNITY_BUILD_INCLUSION TRUE)
		set_property(SOURCE ${platform_windows_ultravnc_SOURCES} APPEND PROPERTY COMPILE_OPTIONS
			-flarge-source-files -Wno-misleading-indentation)
	else()
		message(STATUS "veyon-core: building without UltraVNC - SSPI-based user authentication and user logon via keyboard input are not available")
	endif()
elseif(VEYON_BUILD_LINUX)
	if(WITH_QT6)
		find_package(Qt6 COMPONENTS DBus REQUIRED)
	else()
		find_package(Qt5DBus REQUIRED)
	endif()
	find_package(X11 REQUIRED)
	find_package(PkgConfig REQUIRED)

	target_include_directories(veyon-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/linux)
	# public: the public headers of the Linux platform layer use QtDBus
	target_link_libraries(veyon-core PUBLIC Qt${QT_MAJOR_VERSION}::DBus)
	target_link_libraries(veyon-core PRIVATE ${X11_LIBRARIES})

	# X11 headers define macros such as None
	set_source_files_properties(
		src/platform/linux/CoreFunctionsLinux.cpp
		src/platform/linux/InputDeviceFunctionsLinux.cpp
		src/platform/linux/LinuxKeyboardInput.cpp
		src/platform/linux/UserFunctionsLinux.cpp
		PROPERTIES SKIP_UNITY_BUILD_INCLUSION TRUE)

	pkg_check_modules(procps libproc2)
	if(procps_FOUND)
		target_compile_definitions(veyon-core PRIVATE HAVE_LIBPROC2)
		include(CheckCXXSourceCompiles)
		check_cxx_source_compiles("#include <libproc2/pids.h>
			int main()
			{
			pids_stack* stack = nullptr;
			(void) PIDS_VAL(0, s_int, stack);
			}
			" LIBPROC2_PIDS_VAL_NEW_API)
		if(NOT LIBPROC2_PIDS_VAL_NEW_API)
			target_compile_definitions(veyon-core PRIVATE LIBPROC2_PIDS_VAL_OLD_API)
		endif()
	else()
		pkg_check_modules(procps libprocps)
		if(procps_FOUND)
			target_compile_definitions(veyon-core PRIVATE HAVE_LIBPROCPS)
		else()
			message(FATAL_ERROR "libproc2/libprocps not found")
		endif()
	endif()
	target_include_directories(veyon-core PRIVATE ${procps_INCLUDE_DIRS})
	target_link_libraries(veyon-core PRIVATE ${procps_LDFLAGS})

	pkg_check_modules(fakekey libfakekey)
	if(fakekey_FOUND)
		target_include_directories(veyon-core PRIVATE ${fakekey_INCLUDE_DIRS})
		target_link_libraries(veyon-core PRIVATE ${fakekey_LDFLAGS})
	else()
		target_sources(veyon-core PRIVATE ${libfakekey_DIR}/src/libfakekey.c)
		set_source_files_properties(${libfakekey_DIR}/src/libfakekey.c PROPERTIES
			COMPILE_FLAGS "-Wno-deprecated-declarations -Wno-pointer-sign"
			SKIP_PRECOMPILE_HEADERS TRUE)
		target_include_directories(veyon-core PRIVATE ${libfakekey_DIR})
		target_link_libraries(veyon-core PRIVATE ${X11_XTest_LIB})
	endif()
elseif(VEYON_BUILD_MACOS)
	target_include_directories(veyon-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/macos)

	# Objective-C++ (ARC) without the C++ precompiled header; Apple framework headers (Carbon, AppKit) define
	# names such as Point, Rect or check, so no macOS source takes part in the unity build
	set_source_files_properties(${platform_macos_native_SOURCES} PROPERTIES
		LANGUAGE CXX
		COMPILE_OPTIONS "-x;objective-c++;-fobjc-arc"
		SKIP_PRECOMPILE_HEADERS TRUE)
	set(platform_macos_SOURCES ${platform_SOURCES})
	list(FILTER platform_macos_SOURCES INCLUDE REGEX "/macos/")
	set_source_files_properties(${platform_macos_SOURCES} PROPERTIES SKIP_UNITY_BUILD_INCLUSION TRUE)

	target_link_libraries(veyon-core PRIVATE
		"-framework AppKit"
		"-framework ApplicationServices"
		"-framework Carbon"
		"-framework CoreFoundation"
		"-framework CoreServices"
		"-framework CoreWLAN"
		"-framework Foundation"
		"-framework IOKit"
		"-framework OpenDirectory"
		"-framework Security"
		"-framework ServiceManagement"
		"-framework SystemConfiguration")
endif()

if(WITH_PCH)
	set(PCH ${CMAKE_CURRENT_SOURCE_DIR}/src/PrecompiledHeader.h)
	target_precompile_headers(veyon-core PRIVATE ${PCH})

	add_pch_target(veyon-application-pch ${PCH})
	if(VEYON_BUILD_MACOS)
		# clang refuses to reuse a PCH built with different stack protector flags,
		# so keep the default target options instead of replacing them
		set_property(TARGET veyon-application-pch APPEND PROPERTY COMPILE_OPTIONS "${CMAKE_COMPILE_OPTIONS_PIE}")
	else()
		set_target_properties(veyon-application-pch PROPERTIES COMPILE_OPTIONS "${CMAKE_COMPILE_OPTIONS_PIE}")
	endif()
	set_target_properties(veyon-application-pch PROPERTIES LINK_OPTIONS "${CMAKE_LINK_OPTIONS_PIE}")

	add_pch_target(veyon-library-pch ${PCH})
	set_target_properties(veyon-library-pch PROPERTIES POSITION_INDEPENDENT_CODE TRUE)
endif()

# PkiAuthorityApi (CA host only, capability boundary, 06-pki.md §1)
add_subdirectory(src/pki/authority)
# enrollment server of veyon-service (06-pki.md §6, WP11d, WP11h)
add_subdirectory(src/pki/server)
