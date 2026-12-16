# veyon-pki-server: enrollment server of veyon-service on the CA host (06-pki.md §6–§9, WP11d) on
# top of veyon-pki-authority; same capability boundary (checked in the top-level CMakeLists.txt).
# HTTP transport (WP11h): QHttpServer with Qt HttpServer >= 6.11, otherwise the minimal transport;
# the minimal transport is built always (tests and fuzzing in every build)

add_library(veyon-pki-server STATIC
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentHandler.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentHandler.h
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentHttpServerConnection.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentHttpServerConnection.h
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentHttpServerProtocol.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentHttpServerProtocol.h
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentServer.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentServer.h
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentService.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentService.h
	${CMAKE_CURRENT_SOURCE_DIR}/PkiNameBinding.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiNameBinding.h
	)

set_default_target_properties(veyon-pki-server)
set_target_properties(veyon-pki-server PROPERTIES POSITION_INDEPENDENT_CODE ON AUTOMOC ON)
if(WITH_LTO AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
	# the archive is created with plain ar, so it needs regular object code next to the LTO data
	target_compile_options(veyon-pki-server PRIVATE -ffat-lto-objects)
endif()

target_include_directories(veyon-pki-server PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(veyon-pki-server PUBLIC veyon-pki-authority)
if(VEYON_PKI_SERVER_HAS_QHTTPSERVER)
	target_compile_definitions(veyon-pki-server PUBLIC VEYON_PKI_SERVER_HAS_QHTTPSERVER)
	target_link_libraries(veyon-pki-server PUBLIC Qt6::HttpServer Qt6::Concurrent)
endif()
