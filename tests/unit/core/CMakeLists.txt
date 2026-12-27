# Platform-independent core tests (registered outside the Linux-only guard of tests/unit)

if(WITH_TESTS)

	# the VeyonCrypto tests link veyon-crypto only, so that they also verify that it builds and links
	# without veyon-core (06-pki.md §2)
	add_executable(VeyonCryptoPrimitivesTest VeyonCryptoPrimitivesTest.cpp)
	set_default_target_properties(VeyonCryptoPrimitivesTest)
	target_link_libraries(VeyonCryptoPrimitivesTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-crypto)
	add_test(NAME VeyonCryptoPrimitivesTest COMMAND VeyonCryptoPrimitivesTest)

	# Windows: no OpenSSL configuration file is loaded, wherever OpenSSL looks for one
	add_executable(VeyonCryptoLibraryInitializationTest VeyonCryptoLibraryInitializationTest.cpp)
	set_default_target_properties(VeyonCryptoLibraryInitializationTest)
	target_compile_definitions(VeyonCryptoLibraryInitializationTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(VeyonCryptoLibraryInitializationTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-crypto OpenSSL::Crypto)
	add_test(NAME VeyonCryptoLibraryInitializationTest COMMAND VeyonCryptoLibraryInitializationTest)

	add_executable(VeyonCryptoJwsTest VeyonCryptoJwsTest.cpp)
	set_default_target_properties(VeyonCryptoJwsTest)
	target_link_libraries(VeyonCryptoJwsTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-crypto)
	add_test(NAME VeyonCryptoJwsTest COMMAND VeyonCryptoJwsTest)

	# Replaces the OpenSSL memory functions to check zeroisation before release. This only works
	# before OpenSSL allocates anything, which libraries loaded with Qt Network may already do at
	# load time, so SecureBuffer is compiled in directly instead of linking veyon-crypto.
	add_executable(VeyonCryptoSecureBufferTest
		VeyonCryptoSecureBufferTest.cpp
		${CMAKE_SOURCE_DIR}/crypto/src/CryptoLogging.cpp
		${CMAKE_SOURCE_DIR}/crypto/src/SecureBuffer.cpp
		)
	set_default_target_properties(VeyonCryptoSecureBufferTest)
	target_include_directories(VeyonCryptoSecureBufferTest PRIVATE ${CMAKE_SOURCE_DIR}/crypto/src)
	target_compile_definitions(VeyonCryptoSecureBufferTest PRIVATE OPENSSL_API_COMPAT=10101 veyon_crypto_EXPORTS)
	target_link_libraries(VeyonCryptoSecureBufferTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Core OpenSSL::Crypto)
	add_test(NAME VeyonCryptoSecureBufferTest COMMAND VeyonCryptoSecureBufferTest)

	# uses OpenSSL directly to craft malformed certificates VeyonCrypto never produces
	add_executable(VeyonCryptoPkiTest VeyonCryptoPkiTest.cpp)
	set_default_target_properties(VeyonCryptoPkiTest)
	target_compile_definitions(VeyonCryptoPkiTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(VeyonCryptoPkiTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-crypto-authority OpenSSL::Crypto)
	add_test(NAME VeyonCryptoPkiTest COMMAND VeyonCryptoPkiTest)

	# PkiAuthorityApi of the CA host (06-pki.md §11); an allowed consumer of veyon-pki-authority
	# (capability boundary check in the top-level CMakeLists.txt)
	add_executable(PkiAuthorityTest PkiAuthorityTest.cpp)
	set_default_target_properties(PkiAuthorityTest)
	target_link_libraries(PkiAuthorityTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-pki-authority)
	add_test(NAME PkiAuthorityTest COMMAND PkiAuthorityTest)

	# `veyon-cli tls` commands of the authority plugin (06-pki.md §12, 09-ui.md §8, WP11f)
	set(PKI_AUTHORITY_PLUGIN_SOURCES)
	foreach(source CertificateAuthorityTab EnrollmentRequestModel EnrollmentRequestsTab IssuedCertificateModel
			IssuedCertificatesTab PkiAuthorityOperations PkiAuthorityPlugin PkiAuthorityUi TrustSetupWizard)
		list(APPEND PKI_AUTHORITY_PLUGIN_SOURCES
			${CMAKE_SOURCE_DIR}/plugins/pki-authority/${source}.cpp
			${CMAKE_SOURCE_DIR}/plugins/pki-authority/${source}.h)
	endforeach()

	add_executable(PkiAuthorityCommandsTest PkiAuthorityCommandsTest.cpp MemorySecretStorage.h ${PKI_AUTHORITY_PLUGIN_SOURCES})
	set_default_target_properties(PkiAuthorityCommandsTest)
	target_include_directories(PkiAuthorityCommandsTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/pki-authority)
	target_link_libraries(PkiAuthorityCommandsTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Widgets veyon-pki-authority)
	add_test(NAME PkiAuthorityCommandsTest COMMAND PkiAuthorityCommandsTest)

	# configurator tabs and trust setup wizard of the authority plugin (09-ui.md §2.3-§3)
	add_executable(PkiAuthorityUiTest PkiAuthorityUiTest.cpp MemorySecretStorage.h ${PKI_AUTHORITY_PLUGIN_SOURCES})
	set_default_target_properties(PkiAuthorityUiTest)
	target_compile_definitions(PkiAuthorityUiTest PRIVATE VEYON_BINARY_DIR="${CMAKE_BINARY_DIR}")
	target_include_directories(PkiAuthorityUiTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/pki-authority)
	target_link_libraries(PkiAuthorityUiTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Widgets veyon-pki-authority)
	add_test(NAME PkiAuthorityUiTest COMMAND PkiAuthorityUiTest)

	# wire format of the PKI enrollment API (06-pki.md §6, §9) against the vectors in
	# data/pki-enrollment (shared with the enrollment client tests)
	add_executable(PkiEnrollmentProtocolTest PkiEnrollmentProtocolTest.cpp PkiEnrollmentVectors.qrc)
	set_default_target_properties(PkiEnrollmentProtocolTest)
	target_link_libraries(PkiEnrollmentProtocolTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME PkiEnrollmentProtocolTest COMMAND PkiEnrollmentProtocolTest)

	# enrollment client (06-pki.md §10, WP11e): state machine against a fake server, switch-over of
	# key and certificate, and the HTTP client against a loopback TLS server
	add_executable(PkiEnrollmentClientTest PkiEnrollmentClientTest.cpp CertificateDirectoryTestEnvironment.h
		MemorySecretStorage.h PkiTestCertificates.h)
	set_default_target_properties(PkiEnrollmentClientTest)
	target_compile_definitions(PkiEnrollmentClientTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(PkiEnrollmentClientTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core OpenSSL::Crypto)
	add_test(NAME PkiEnrollmentClientTest COMMAND PkiEnrollmentClientTest)

	add_executable(PkiEnrollmentHttpClientTest PkiEnrollmentHttpClientTest.cpp PkiTestCertificates.h)
	set_default_target_properties(PkiEnrollmentHttpClientTest)
	target_compile_definitions(PkiEnrollmentHttpClientTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(PkiEnrollmentHttpClientTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core OpenSSL::Crypto)
	add_test(NAME PkiEnrollmentHttpClientTest COMMAND PkiEnrollmentHttpClientTest)

	# end to end: enrollment client against the enrollment server and PkiAuthority (WP11d)
	add_executable(PkiEnrollmentClientServerTest PkiEnrollmentClientServerTest.cpp
		CertificateDirectoryTestEnvironment.h MemorySecretStorage.h)
	set_default_target_properties(PkiEnrollmentClientServerTest)
	target_link_libraries(PkiEnrollmentClientServerTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-pki-server)
	add_test(NAME PkiEnrollmentClientServerTest COMMAND PkiEnrollmentClientServerTest)

	# enrollment server (06-pki.md §5–§9, WP11d): token, request store, name binding, handler and
	# HTTPS listener; an allowed consumer of veyon-pki-authority
	add_executable(PkiEnrollmentServerTest PkiEnrollmentServerTest.cpp PkiEnrollmentVectors.qrc)
	set_default_target_properties(PkiEnrollmentServerTest)
	target_link_libraries(PkiEnrollmentServerTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-pki-server)
	add_test(NAME PkiEnrollmentServerTest COMMAND PkiEnrollmentServerTest)

	add_executable(ProcessHelperTest ProcessHelperTest.cpp)
	set_default_target_properties(ProcessHelperTest)
	target_link_libraries(ProcessHelperTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	# needs a POSIX shell
	if(NOT VEYON_BUILD_WINDOWS)
		add_test(NAME ProcessHelperTest COMMAND ProcessHelperTest)
	endif()

	# known-answer tests against fixtures produced with Veyon 4.x (QCA); OpenSSL is used directly to
	# create signatures and ciphertexts with paddings VeyonCrypto never produces
	add_executable(VeyonCryptoLegacyRsaTest VeyonCryptoLegacyRsaTest.cpp VeyonCryptoLegacyRsaTest.qrc Veyon411Vectors.qrc)
	set_default_target_properties(VeyonCryptoLegacyRsaTest)
	target_compile_definitions(VeyonCryptoLegacyRsaTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(VeyonCryptoLegacyRsaTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-crypto OpenSSL::Crypto)
	add_test(NAME VeyonCryptoLegacyRsaTest COMMAND VeyonCryptoLegacyRsaTest)

	# PkiPublicApi; test certificates are crafted with OpenSSL directly (PkiTestCertificates.h), so
	# that the tests do not need veyon-crypto-authority (capability boundary, 06-pki.md §1)
	add_executable(TlsPeerVerifierTest TlsPeerVerifierTest.cpp PkiTestCertificates.h)
	set_default_target_properties(TlsPeerVerifierTest)
	target_compile_definitions(TlsPeerVerifierTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(TlsPeerVerifierTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core OpenSSL::Crypto)
	add_test(NAME TlsPeerVerifierTest COMMAND TlsPeerVerifierTest)

	add_executable(TrustBundleTest TrustBundleTest.cpp PkiTestCertificates.h)
	set_default_target_properties(TrustBundleTest)
	target_compile_definitions(TrustBundleTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(TrustBundleTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core OpenSSL::Crypto)
	add_test(NAME TrustBundleTest COMMAND TrustBundleTest)

	# TLS sniffing listener of the session and demo servers (05-tls.md §1–3, §8, §10)
	add_executable(SniffClassifierTest SniffClassifierTest.cpp)
	set_default_target_properties(SniffClassifierTest)
	target_link_libraries(SniffClassifierTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME SniffClassifierTest COMMAND SniffClassifierTest)

	add_executable(TlsHostCredentialsTest TlsHostCredentialsTest.cpp TlsTestHostCredentials.h PkiTestCertificates.h)
	set_default_target_properties(TlsHostCredentialsTest)
	target_compile_definitions(TlsHostCredentialsTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(TlsHostCredentialsTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core OpenSSL::Crypto)
	add_test(NAME TlsHostCredentialsTest COMMAND TlsHostCredentialsTest)

	# self-signed default host certificate of veyon-service (05-tls.md §2a)
	add_executable(TlsDefaultHostCertificateTest TlsDefaultHostCertificateTest.cpp TlsTestHostCredentials.h PkiTestCertificates.h)
	set_default_target_properties(TlsDefaultHostCertificateTest)
	target_compile_definitions(TlsDefaultHostCertificateTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(TlsDefaultHostCertificateTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core OpenSSL::Crypto)
	add_test(NAME TlsDefaultHostCertificateTest COMMAND TlsDefaultHostCertificateTest)

	# Windows: directories only SYSTEM and Administrators may change (needs an elevated process)
	if(VEYON_BUILD_WINDOWS)
		add_executable(WindowsTrustedDirectoryTest WindowsTrustedDirectoryTest.cpp)
		set_default_target_properties(WindowsTrustedDirectoryTest)
		target_link_libraries(WindowsTrustedDirectoryTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
		add_test(NAME WindowsTrustedDirectoryTest COMMAND WindowsTrustedDirectoryTest)
	endif()

	add_executable(TlsSniffingServerTest TlsSniffingServerTest.cpp TlsTestHostCredentials.h PkiTestCertificates.h)
	set_default_target_properties(TlsSniffingServerTest)
	target_compile_definitions(TlsSniffingServerTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(TlsSniffingServerTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core OpenSSL::Crypto)
	add_test(NAME TlsSniffingServerTest COMMAND TlsSniffingServerTest)

	# the session server's VNC proxy behind the sniffing listener
	add_executable(VncProxyServerTlsTest
		VncProxyServerTlsTest.cpp
		TlsTestHostCredentials.h
		PkiTestCertificates.h
		${CMAKE_SOURCE_DIR}/server/src/VncProxyConnection.cpp
		${CMAKE_SOURCE_DIR}/server/src/VncProxyServer.cpp
		)
	set_default_target_properties(VncProxyServerTlsTest)
	target_include_directories(VncProxyServerTlsTest PRIVATE ${CMAKE_SOURCE_DIR}/server/src)
	target_compile_definitions(VncProxyServerTlsTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(VncProxyServerTlsTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core OpenSSL::Crypto)
	if(VEYON_BUILD_WINDOWS)
		# the RFB headers need winsock2.h before windows.h (veyon-server gets it from its precompiled header)
		target_compile_options(VncProxyServerTlsTest PRIVATE -include winsock2.h)
	endif()
	# not registered on Windows yet: the TLS cases need the OpenSSL backend, which MSYS2 lacks (the
	# platform layer it needs as well is part of veyon-core now, see WP6 review R3)
	if(NOT VEYON_BUILD_WINDOWS)
		add_test(NAME VncProxyServerTlsTest COMMAND VncProxyServerTlsTest)
	endif()

	# VncConnection against a scripted RFB server: messages buffered by libvncclient and messages
	# split across TCP segments
	add_executable(VncConnectionBufferedDataTest VncConnectionBufferedDataTest.cpp)
	set_default_target_properties(VncConnectionBufferedDataTest)
	target_link_libraries(VncConnectionBufferedDataTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	target_include_directories(VncConnectionBufferedDataTest PRIVATE ${VEYON_LIBVNCCLIENT_INCLUDE_DIRS})
	if(VEYON_BUNDLED_LIBVNCCLIENT)
		# veyon-core does not export the functions of its private libvncclient
		target_link_libraries(VncConnectionBufferedDataTest PRIVATE vncclient)
	endif()
	# rfb/threading.h
	target_compile_options(VncConnectionBufferedDataTest PRIVATE -Wno-parentheses)
	if(VEYON_BUILD_WINDOWS)
		# the RFB headers need winsock2.h before windows.h
		target_compile_options(VncConnectionBufferedDataTest PRIVATE -include winsock2.h)
	endif()
	add_test(NAME VncConnectionBufferedDataTest COMMAND VncConnectionBufferedDataTest)
	# master TLS transport through the libvncclient socket hooks (05-tls.md §4, WP7)
	add_executable(VncClientTransportTest VncClientTransportTest.cpp TestNetworkProxy.h TlsTestHostCredentials.h PkiTestCertificates.h)
	set_default_target_properties(VncClientTransportTest)
	target_include_directories(VncClientTransportTest PRIVATE ${VEYON_LIBVNCCLIENT_INCLUDE_DIRS})
	# rfb/threading.h
	target_compile_options(VncClientTransportTest PRIVATE -Wno-parentheses)
	target_compile_definitions(VncClientTransportTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(VncClientTransportTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core OpenSSL::Crypto)
	if(VEYON_BUNDLED_LIBVNCCLIENT)
		# veyon-core does not export the functions of its private libvncclient
		target_link_libraries(VncClientTransportTest PRIVATE vncclient)
	endif()
	if(VEYON_BUILD_WINDOWS)
		# the RFB headers need winsock2.h before windows.h
		target_compile_options(VncClientTransportTest PRIVATE -include winsock2.h)
	endif()
	add_test(NAME VncClientTransportTest COMMAND VncClientTransportTest)

	# `veyon-cli tls pins collect` (05-tls.md §5.5, WP7)
	add_executable(TlsPinCollectorTest TlsPinCollectorTest.cpp TestNetworkProxy.h TlsTestHostCredentials.h PkiTestCertificates.h)
	set_default_target_properties(TlsPinCollectorTest)
	target_compile_definitions(TlsPinCollectorTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(TlsPinCollectorTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core OpenSSL::Crypto)
	add_test(NAME TlsPinCollectorTest COMMAND TlsPinCollectorTest)

	add_executable(IpcChannelTest IpcChannelTest.cpp)
	set_default_target_properties(IpcChannelTest)
	target_link_libraries(IpcChannelTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME IpcChannelTest COMMAND IpcChannelTest)

	# veyon-cli module dispatch, also of a module provided by several plugins (`tls`)
	add_executable(CommandLineDispatcherTest CommandLineDispatcherTest.cpp)
	set_default_target_properties(CommandLineDispatcherTest)
	target_link_libraries(CommandLineDispatcherTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME CommandLineDispatcherTest COMMAND CommandLineDispatcherTest)

	# values survive the validation pass of VariantStream::read() (Qt 6.12.1 regression)
	add_executable(VariantStreamTest VariantStreamTest.cpp)
	set_default_target_properties(VariantStreamTest)
	target_link_libraries(VariantStreamTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME VariantStreamTest COMMAND VariantStreamTest)

	# server-side cache and request collection of the IdentifyUser feature (MonitoringMode)
	add_executable(UserIdentificationCacheTest UserIdentificationCacheTest.cpp)
	set_default_target_properties(UserIdentificationCacheTest)
	target_link_libraries(UserIdentificationCacheTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME UserIdentificationCacheTest COMMAND UserIdentificationCacheTest)

	add_executable(AuthenticationLimiterTest
		AuthenticationLimiterTest.cpp
		)
	set_default_target_properties(AuthenticationLimiterTest)
	target_link_libraries(AuthenticationLimiterTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME AuthenticationLimiterTest COMMAND AuthenticationLimiterTest)

	# credential check of master and configurator through the local server (02-ipc.md §6b)
	add_executable(LocalCredentialsVerifierTest LocalCredentialsVerifierTest.cpp TlsTestHostCredentials.h PkiTestCertificates.h)
	set_default_target_properties(LocalCredentialsVerifierTest)
	target_compile_definitions(LocalCredentialsVerifierTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(LocalCredentialsVerifierTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Network veyon-core OpenSSL::Crypto)
	add_test(NAME LocalCredentialsVerifierTest COMMAND LocalCredentialsVerifierTest)

	add_executable(ServiceIpcCommandHandlerTest
		ServiceIpcCommandHandlerTest.cpp
		)
	set_default_target_properties(ServiceIpcCommandHandlerTest)
	target_link_libraries(ServiceIpcCommandHandlerTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME ServiceIpcCommandHandlerTest COMMAND ServiceIpcCommandHandlerTest)

	# UIDs of directory objects
	add_executable(DirectoryObjectTest DirectoryObjectTest.cpp)
	set_default_target_properties(DirectoryObjectTest)
	target_link_libraries(DirectoryObjectTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME DirectoryObjectTest COMMAND DirectoryObjectTest)

	# directory and user-groups broker (04-directory-broker.md §7)
	add_executable(DirectoryBrokerTest DirectoryBrokerTest.cpp DummyDirectoryPlugin.h)
	set_default_target_properties(DirectoryBrokerTest)
	target_link_libraries(DirectoryBrokerTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME DirectoryBrokerTest COMMAND DirectoryBrokerTest)

	# fail-closed access control decisions on directory failures
	add_executable(DirectoryAccessControlTest DirectoryAccessControlTest.cpp)
	set_default_target_properties(DirectoryAccessControlTest)
	target_link_libraries(DirectoryAccessControlTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME DirectoryAccessControlTest COMMAND DirectoryAccessControlTest)

	# grace period and re-check wiring of the session server
	add_executable(ServerAccessControlManagerTest
		ServerAccessControlManagerTest.cpp
		${CMAKE_SOURCE_DIR}/server/src/ServerAccessControlManager.cpp
		${CMAKE_SOURCE_DIR}/server/src/ServerAccessControlManager.h
		)
	set_default_target_properties(ServerAccessControlManagerTest)
	target_include_directories(ServerAccessControlManagerTest PRIVATE ${CMAKE_SOURCE_DIR}/server/src)
	target_link_libraries(ServerAccessControlManagerTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME ServerAccessControlManagerTest COMMAND ServerAccessControlManagerTest)

	# SecretStore, SecretReference, legacy secret migration and encrypted secret exports
	# (03-secretstore-config.md §6); the platform backends are tested separately
	add_executable(SecretStoreTest SecretStoreTest.cpp Veyon411Vectors.qrc)
	set_default_target_properties(SecretStoreTest)
	target_compile_definitions(SecretStoreTest PRIVATE VEYON_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
	target_link_libraries(SecretStoreTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME SecretStoreTest COMMAND SecretStoreTest)

	# registry of secret properties declared by core and the plugins (03-secretstore-config.md §3a)
	include(BuildVeyonPlugin)
	add_library(secret-properties-test-plugin MODULE secret-properties/SecretPropertiesTestPlugin.cpp)
	target_link_libraries(secret-properties-test-plugin PRIVATE veyon-core)
	add_veyon_plugin_build_version(secret-properties-test-plugin)

	add_executable(SecretPropertyRegistryTest SecretPropertyRegistryTest.cpp)
	set_default_target_properties(SecretPropertyRegistryTest)
	add_dependencies(SecretPropertyRegistryTest secret-properties-test-plugin)
	target_compile_definitions(SecretPropertyRegistryTest PRIVATE
		SECRET_PROPERTIES_TEST_PLUGIN_FILE_PATH="$<TARGET_FILE:secret-properties-test-plugin>")
	target_link_libraries(SecretPropertyRegistryTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME SecretPropertyRegistryTest COMMAND SecretPropertyRegistryTest)

	# veyon-cli reading of secrets and writing of exports
	add_executable(SecretInputOutputTest SecretInputOutputTest.cpp)
	set_default_target_properties(SecretInputOutputTest)
	target_link_libraries(SecretInputOutputTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME SecretInputOutputTest COMMAND SecretInputOutputTest)

	# LdapClient never binds without its bind password (no unauthenticated/anonymous fallback)
	if(TARGET kldap-light)
		add_executable(LdapClientBindTest
			LdapClientBindTest.cpp
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapClient.cpp
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapConfiguration.cpp
			)
		set_default_target_properties(LdapClientBindTest)
		target_include_directories(LdapClientBindTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/ldap
			${CMAKE_SOURCE_DIR}/plugins/vncserver/external ${Ldap_INCLUDE_DIRS})
		target_link_libraries(LdapClientBindTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core kldap-light)
		add_test(NAME LdapClientBindTest COMMAND LdapClientBindTest)
		if(VEYON_BUILD_WINDOWS)
			# kldap-light.dll is not next to the test executable
			set_tests_properties(LdapClientBindTest PROPERTIES
				ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:kldap-light>")
		endif()

		# the test buttons don't test a changed bind password before it is stored (review A1)
		add_executable(LdapConfigurationPageTest
			LdapConfigurationPageTest.cpp
			ModalDriver.h
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapBrowseDialog.cpp
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapBrowseModel.cpp
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapClient.cpp
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapConfiguration.cpp
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapConfigurationPage.cpp
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapDirectory.cpp
			)
		set_default_target_properties(LdapConfigurationPageTest)
		target_include_directories(LdapConfigurationPageTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/ldap
			${CMAKE_SOURCE_DIR}/plugins/vncserver/external ${Ldap_INCLUDE_DIRS})
		target_link_libraries(LdapConfigurationPageTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Widgets veyon-core kldap-light)
		add_test(NAME LdapConfigurationPageTest COMMAND LdapConfigurationPageTest)
		if(VEYON_BUILD_WINDOWS)
			set_tests_properties(LdapConfigurationPageTest PROPERTIES
				ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:kldap-light>")
		endif()

		# search status: result codes, timeouts, lost connections (fail-closed queries)
		add_executable(LdapClientQueryTest
			LdapClientQueryTest.cpp
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapClient.cpp
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapConfiguration.cpp
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapDirectory.cpp
			${CMAKE_SOURCE_DIR}/plugins/ldap/LdapObjectDirectory.cpp
			)
		set_default_target_properties(LdapClientQueryTest)
		target_include_directories(LdapClientQueryTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/ldap ${Ldap_INCLUDE_DIRS})
		target_link_libraries(LdapClientQueryTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Network veyon-core kldap-light)
		add_test(NAME LdapClientQueryTest COMMAND LdapClientQueryTest)
		if(VEYON_BUILD_WINDOWS)
			set_tests_properties(LdapClientQueryTest PROPERTIES
				ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:kldap-light>")
		endif()
	endif()

	# DNS name per computer of the builtin directory (TLS verification of IP targets, WP7)
	add_executable(BuiltinDirectoryDnsNameTest
		BuiltinDirectoryDnsNameTest.cpp
		${CMAKE_SOURCE_DIR}/plugins/builtindirectory/BuiltinDirectory.cpp
		)
	set_default_target_properties(BuiltinDirectoryDnsNameTest)
	target_include_directories(BuiltinDirectoryDnsNameTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/builtindirectory)
	target_link_libraries(BuiltinDirectoryDnsNameTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME BuiltinDirectoryDnsNameTest COMMAND BuiltinDirectoryDnsNameTest)

	# redaction of sensitive feature arguments in logs (05-tls.md §7a), with the plugins of the build tree
	add_executable(FeatureMessageRedactionTest FeatureMessageRedactionTest.cpp)
	set_default_target_properties(FeatureMessageRedactionTest)
	target_link_libraries(FeatureMessageRedactionTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Widgets veyon-core)
	add_dependencies(FeatureMessageRedactionTest usersessioncontrol demo remoteaccess filetransfer)
	add_test(NAME FeatureMessageRedactionTest COMMAND FeatureMessageRedactionTest)

	# demo over TLS with an ephemeral key pinned through the Veyon connection (05-tls.md §8a, §10)
	add_executable(DemoTlsTest
		DemoTlsTest.cpp
		${CMAKE_SOURCE_DIR}/plugins/demo/DemoServer.cpp
		${CMAKE_SOURCE_DIR}/plugins/demo/DemoServerConnection.cpp
		${CMAKE_SOURCE_DIR}/plugins/demo/DemoServerPinRequest.cpp
		${CMAKE_SOURCE_DIR}/plugins/demo/DemoServerProtocol.cpp
		${CMAKE_SOURCE_DIR}/plugins/demo/DemoTls.cpp
		)
	set_default_target_properties(DemoTlsTest)
	target_include_directories(DemoTlsTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/demo)
	target_link_libraries(DemoTlsTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	if(VEYON_BUILD_WINDOWS)
		# the RFB headers need winsock2.h before windows.h
		target_compile_options(DemoTlsTest PRIVATE -include winsock2.h)
	endif()
	add_test(NAME DemoTlsTest COMMAND DemoTlsTest)

	# the ephemeral demo server key with the demo plugin of the build tree: only its pin leaves the
	# demo server worker (05-tls.md §8a.1)
	add_executable(DemoFeaturePluginTest
		DemoFeaturePluginTest.cpp
		TestVeyonServer.h
		TlsTestHostCredentials.h
		PkiTestCertificates.h
		${CMAKE_SOURCE_DIR}/server/src/ServerAuthenticationManager.cpp
		)
	set_default_target_properties(DemoFeaturePluginTest)
	target_include_directories(DemoFeaturePluginTest PRIVATE ${CMAKE_SOURCE_DIR}/server/src)
	target_compile_definitions(DemoFeaturePluginTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(DemoFeaturePluginTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Widgets veyon-core OpenSSL::Crypto)
	add_dependencies(DemoFeaturePluginTest demo)
	# the demo plugin's worker state lasts for the process, so these test functions run on their own
	add_test(NAME DemoFeaturePluginTest COMMAND DemoFeaturePluginTest)
	foreach(DEMO_TEST_FUNCTION demoClientWithInvalidClientMode demoClientWithMalformedPin demoClientReplacedOnlyForNewPin workerErrors workerReportsNewKeyUnasked)
		add_test(NAME DemoFeaturePluginTest_${DEMO_TEST_FUNCTION} COMMAND DemoFeaturePluginTest ${DEMO_TEST_FUNCTION})
	endforeach()

	# UserLogin only over TLS (05-tls.md §7)
	add_executable(UserSessionControlTest
		UserSessionControlTest.cpp
		TestVeyonServer.h
		TlsTestHostCredentials.h
		PkiTestCertificates.h
		${CMAKE_SOURCE_DIR}/server/src/ServerAuthenticationManager.cpp
		${CMAKE_SOURCE_DIR}/cli/src/FeatureCommands.cpp
		)
	set_default_target_properties(UserSessionControlTest)
	target_include_directories(UserSessionControlTest PRIVATE ${CMAKE_SOURCE_DIR}/server/src ${CMAKE_SOURCE_DIR}/cli/src)
	target_compile_definitions(UserSessionControlTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(UserSessionControlTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Widgets veyon-core OpenSSL::Crypto)
	add_dependencies(UserSessionControlTest usersessioncontrol textmessage)
	add_test(NAME UserSessionControlTest COMMAND UserSessionControlTest)

	# presentation of the connection security in the master (09-ui.md §7)
	add_executable(MasterTransportStateTest
		MasterTransportStateTest.cpp
		${CMAKE_SOURCE_DIR}/master/src/LocalServerWatch.cpp
		${CMAKE_SOURCE_DIR}/master/src/TransportStateInfo.cpp
		${CMAKE_SOURCE_DIR}/master/resources/master.qrc
		)
	set_default_target_properties(MasterTransportStateTest)
	target_include_directories(MasterTransportStateTest PRIVATE ${CMAKE_SOURCE_DIR}/master/src)
	target_link_libraries(MasterTransportStateTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME MasterTransportStateTest COMMAND MasterTransportStateTest)

	# location of the own computer in the master with directories filled asynchronously (04-directory-broker.md §3)
	add_executable(MasterComputerManagerTest
		MasterComputerManagerTest.cpp
		${CMAKE_SOURCE_DIR}/master/src/CheckableItemProxyModel.cpp
		${CMAKE_SOURCE_DIR}/master/src/ComputerManager.cpp
		${CMAKE_SOURCE_DIR}/master/src/ComputerSelectPanel.cpp
		${CMAKE_SOURCE_DIR}/master/src/DirectoryFilterProxyModel.cpp
		${CMAKE_SOURCE_DIR}/master/src/DirectoryOverlayDataModel.cpp
		${CMAKE_SOURCE_DIR}/master/src/DirectoryTreeModel.cpp
		${CMAKE_SOURCE_DIR}/master/src/KExtraColumnsProxyModel.cpp
		${CMAKE_SOURCE_DIR}/master/src/LocationDialog.cpp
		${CMAKE_SOURCE_DIR}/master/src/UserConfiguration.cpp
		)
	set_default_target_properties(MasterComputerManagerTest)
	target_include_directories(MasterComputerManagerTest PRIVATE ${CMAKE_SOURCE_DIR}/master/src)
	target_link_libraries(MasterComputerManagerTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Widgets veyon-core)
	add_test(NAME MasterComputerManagerTest COMMAND MasterComputerManagerTest)

	# screenshots of the master's connection security UI for the visual check (09-ui.md §0); set
	# VEYON_SCREENSHOT_DIR to keep the images
	add_executable(MasterScreenshotsTest
		MasterScreenshotsTest.cpp
		${CMAKE_SOURCE_DIR}/master/src/ComputerItemDelegate.cpp
		${CMAKE_SOURCE_DIR}/master/src/DirectoryTreeModel.cpp
		${CMAKE_SOURCE_DIR}/master/src/TransportStateInfo.cpp
		${CMAKE_SOURCE_DIR}/master/src/TransportSummaryButton.cpp
		${CMAKE_SOURCE_DIR}/master/resources/master.qrc
		)
	set_default_target_properties(MasterScreenshotsTest)
	target_compile_definitions(MasterScreenshotsTest PRIVATE VEYON_BINARY_DIR="${CMAKE_BINARY_DIR}")
	target_include_directories(MasterScreenshotsTest PRIVATE ${CMAKE_SOURCE_DIR}/master/src)
	target_compile_definitions(MasterScreenshotsTest PRIVATE VEYON_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
	target_link_libraries(MasterScreenshotsTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Widgets veyon-core)
	add_dependencies(MasterScreenshotsTest usersessioncontrol)
	add_test(NAME MasterScreenshotsTest COMMAND MasterScreenshotsTest)

	# debug output of the WebAPI plugin (05-tls.md §7a)
	if(WITH_WEBAPI)
		add_executable(WebApiLogRedactionTest WebApiLogRedactionTest.cpp)
		set_default_target_properties(WebApiLogRedactionTest)
		target_include_directories(WebApiLogRedactionTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/webapi)
		target_link_libraries(WebApiLogRedactionTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Concurrent veyon-core)
		add_test(NAME WebApiLogRedactionTest COMMAND WebApiLogRedactionTest)
	endif()

	# pre-auth hardening of the master (ComputerConnection) and the server (VncServerProtocol,
	# ServerAuthenticationManager) and 4.11 interoperability (05-tls.md §6)
	add_executable(VeyonAuthenticationTest
		VeyonAuthenticationTest.cpp
		Veyon411Vectors.qrc
		${CMAKE_SOURCE_DIR}/server/src/ServerAuthenticationManager.cpp
		)
	set_default_target_properties(VeyonAuthenticationTest)
	target_include_directories(VeyonAuthenticationTest PRIVATE ${CMAKE_SOURCE_DIR}/server/src)
	target_link_libraries(VeyonAuthenticationTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Network veyon-core)
	add_test(NAME VeyonAuthenticationTest COMMAND VeyonAuthenticationTest)

	# key files and key pair IDs of the AuthKeys plugin (formats of 4.11)
	add_executable(AuthKeysManagerTest
		AuthKeysManagerTest.cpp
		Veyon411Vectors.qrc
		${CMAKE_SOURCE_DIR}/plugins/authkeys/AuthKeysManager.cpp
		)
	set_default_target_properties(AuthKeysManagerTest)
	target_include_directories(AuthKeysManagerTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/authkeys)
	target_link_libraries(AuthKeysManagerTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME AuthKeysManagerTest COMMAND AuthKeysManagerTest)

	# credential rule and key file authentication bound to the server identity end to end, with
	# the master's TLS transport and the real server authentication (05-tls.md §6, §6b)
	add_executable(VeyonAuthenticationTlsTest
		VeyonAuthenticationTlsTest.cpp
		TestNetworkProxy.h
		TestVeyonServer.h
		TlsTestHostCredentials.h
		PkiTestCertificates.h
		${CMAKE_SOURCE_DIR}/server/src/ServerAuthenticationManager.cpp
		)
	set_default_target_properties(VeyonAuthenticationTlsTest)
	target_include_directories(VeyonAuthenticationTlsTest PRIVATE ${CMAKE_SOURCE_DIR}/server/src)
	target_compile_definitions(VeyonAuthenticationTlsTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(VeyonAuthenticationTlsTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Network veyon-core OpenSSL::Crypto)
	add_test(NAME VeyonAuthenticationTlsTest COMMAND VeyonAuthenticationTlsTest)

	# logon credentials in the service data blob (05-tls.md §7)
	add_executable(PersistentLogonCredentialsTest
		PersistentLogonCredentialsTest.cpp
		)
	set_default_target_properties(PersistentLogonCredentialsTest)
	target_link_libraries(PersistentLogonCredentialsTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core)
	add_test(NAME PersistentLogonCredentialsTest COMMAND PersistentLogonCredentialsTest)

	if(VEYON_BUILD_WINDOWS)
		# DACLs of the IPC endpoint pipes (02-ipc.md §1, §6a)
		add_executable(IpcPipeSecurityTest IpcPipeSecurityTest.cpp)
		set_default_target_properties(IpcPipeSecurityTest)
		target_link_libraries(IpcPipeSecurityTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core advapi32)
		add_test(NAME IpcPipeSecurityTest COMMAND IpcPipeSecurityTest)

		# log file directories and the protected DACL of the system log file directory (WP23)
		add_executable(WindowsLogFileDirectoryTest
			WindowsLogFileDirectoryTest.cpp
			)
		set_default_target_properties(WindowsLogFileDirectoryTest)
		target_link_libraries(WindowsLogFileDirectoryTest PRIVATE Qt${QT_MAJOR_VERSION}::Test veyon-core advapi32)
		add_test(NAME WindowsLogFileDirectoryTest COMMAND WindowsLogFileDirectoryTest)
	endif()

	# configurator and CLI part of the connection security UI (09-ui.md §2, §5, §6, §8, WP8a)
	set(CONNECTION_SECURITY_UI_SOURCES
		${CMAKE_SOURCE_DIR}/configurator/src/ConnectionSecurityInfoBar.cpp
		${CMAKE_SOURCE_DIR}/configurator/src/ConnectionSecurityInfoBar.h
		${CMAKE_SOURCE_DIR}/plugins/pki/ConnectionSecurityPage.cpp
		${CMAKE_SOURCE_DIR}/plugins/pki/ConnectionSecurityPage.h
		${CMAKE_SOURCE_DIR}/plugins/pki/ConnectionSecurityStatus.cpp
		${CMAKE_SOURCE_DIR}/plugins/pki/ConnectionSecurityStatus.h
		${CMAKE_SOURCE_DIR}/plugins/pki/HardenDialog.cpp
		${CMAKE_SOURCE_DIR}/plugins/pki/HardenDialog.h
		${CMAKE_SOURCE_DIR}/plugins/pki/PinCollectDialog.cpp
		${CMAKE_SOURCE_DIR}/plugins/pki/PinCollectDialog.h
		${CMAKE_SOURCE_DIR}/plugins/pki/PinCollectModel.cpp
		${CMAKE_SOURCE_DIR}/plugins/pki/PinCollectModel.h
		${CMAKE_SOURCE_DIR}/plugins/pki/PinCollectTargets.cpp
		${CMAKE_SOURCE_DIR}/plugins/pki/PinCollectTargets.h
		${CMAKE_SOURCE_DIR}/plugins/pki/PinEntryDialog.cpp
		${CMAKE_SOURCE_DIR}/plugins/pki/PinEntryDialog.h
		${CMAKE_SOURCE_DIR}/plugins/pki/PkiPlugin.cpp
		${CMAKE_SOURCE_DIR}/plugins/pki/PkiPlugin.h
		${CMAKE_SOURCE_DIR}/plugins/pki/pki.qrc
		)

	add_executable(ConnectionSecurityUiTest ConnectionSecurityUiTest.cpp MemorySecretStorage.h PkiTestCertificates.h ${CONNECTION_SECURITY_UI_SOURCES})
	set_default_target_properties(ConnectionSecurityUiTest)
	target_compile_definitions(ConnectionSecurityUiTest PRIVATE VEYON_BINARY_DIR="${CMAKE_BINARY_DIR}")
	target_include_directories(ConnectionSecurityUiTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/pki ${CMAKE_SOURCE_DIR}/configurator/src)
	target_compile_definitions(ConnectionSecurityUiTest PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(ConnectionSecurityUiTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Widgets veyon-core OpenSSL::Crypto)
	add_test(NAME ConnectionSecurityUiTest COMMAND ConnectionSecurityUiTest)

	add_executable(SecretFieldTest SecretFieldTest.cpp)
	set_default_target_properties(SecretFieldTest)
	target_link_libraries(SecretFieldTest PRIVATE Qt${QT_MAJOR_VERSION}::Test Qt${QT_MAJOR_VERSION}::Widgets veyon-core)
	add_test(NAME SecretFieldTest COMMAND SecretFieldTest)

	# renders the UI with sample data for the visual review (not a test):
	# ConnectionSecurityFigures <output directory>
	add_executable(ConnectionSecurityFigures
		ConnectionSecurityFigures.cpp
		TlsTestHostCredentials.h
		PkiTestCertificates.h
		${CONNECTION_SECURITY_UI_SOURCES}
		)
	set_default_target_properties(ConnectionSecurityFigures)
	target_compile_definitions(ConnectionSecurityFigures PRIVATE VEYON_BINARY_DIR="${CMAKE_BINARY_DIR}")
	set_target_properties(ConnectionSecurityFigures PROPERTIES AUTOUIC_SEARCH_PATHS ${CMAKE_SOURCE_DIR}/configurator/src)
	target_include_directories(ConnectionSecurityFigures PRIVATE ${CMAKE_SOURCE_DIR}/plugins/pki ${CMAKE_SOURCE_DIR}/configurator/src)
	target_compile_definitions(ConnectionSecurityFigures PRIVATE OPENSSL_API_COMPAT=10101)
	target_link_libraries(ConnectionSecurityFigures PRIVATE Qt${QT_MAJOR_VERSION}::Widgets Qt${QT_MAJOR_VERSION}::Test veyon-core OpenSSL::Crypto)

endif()
