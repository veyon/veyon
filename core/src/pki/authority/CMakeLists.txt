# veyon-pki-authority: PkiAuthorityApi of the CA host (06-pki.md §1, §11) - CA creation, issuance,
# revocation, issue log, PKI state and CA key backup on top of veyon-crypto-authority.
#
# Capability boundary (06-pki.md §1): a static library that only veyon-service (enrollment server,
# WP11d) and the authority plugin of veyon-cli/veyon-configurator (WP11f) may link; never
# veyon-core or veyon-master/-server/-worker (checked at configure time in the top-level
# CMakeLists.txt).

add_library(veyon-pki-authority STATIC
	${CMAKE_CURRENT_SOURCE_DIR}/PkiAuthority.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiAuthority.h
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentToken.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiEnrollmentToken.h
	${CMAKE_CURRENT_SOURCE_DIR}/PkiIssueLog.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiIssueLog.h
	${CMAKE_CURRENT_SOURCE_DIR}/PkiLocalAuthority.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiLocalAuthority.h
	${CMAKE_CURRENT_SOURCE_DIR}/PkiRequestStore.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiRequestStore.h
	${CMAKE_CURRENT_SOURCE_DIR}/PkiState.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/PkiState.h
	)

set_default_target_properties(veyon-pki-authority)
set_target_properties(veyon-pki-authority PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(WITH_LTO AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
	# the archive is created with plain ar, so it needs regular object code next to the LTO data
	target_compile_options(veyon-pki-authority PRIVATE -ffat-lto-objects)
endif()

target_include_directories(veyon-pki-authority PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(veyon-pki-authority PUBLIC veyon-core veyon-crypto-authority)
