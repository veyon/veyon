include(BuildVeyonApplication)

build_veyon_application(veyon-service
	NAME Service
	SOURCES
	src/main.cpp
	src/PkiEnrollmentClientService.cpp
	src/PkiEnrollmentClientService.h)

# enrollment client (06-pki.md §10): the CA host issues its own certificate locally
target_link_libraries(veyon-service PRIVATE veyon-pki-authority)

if(WITH_PKI_SERVER)
	target_link_libraries(veyon-service PRIVATE veyon-pki-server)
endif()

if(VEYON_BUILD_LINUX)
	configure_file(${CMAKE_CURRENT_SOURCE_DIR}/veyon.service.in ${CMAKE_CURRENT_BINARY_DIR}/veyon.service @ONLY)
	install(FILES ${CMAKE_CURRENT_BINARY_DIR}/veyon.service DESTINATION ${SYSTEMD_SERVICE_INSTALL_DIR})
	# Wayland: the server gets the TLS host key only if other processes of the session user
	# can't attach to it (02-ipc.md §1a.4)
	install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/11-veyon-ptrace.conf DESTINATION ${SYSCTL_INSTALL_DIR})
endif()
