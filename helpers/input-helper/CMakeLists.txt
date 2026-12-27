add_executable(veyon-input-helper input-block-helper.c)

set_default_target_properties(veyon-input-helper)

set_target_properties(veyon-input-helper PROPERTIES
	C_STANDARD 11
	C_STANDARD_REQUIRED ON
)

# the helper only serves the installed programs (see build_veyon_application() for their location)
set(VEYON_INPUT_HELPER_DEFINITIONS
	VEYON_SERVICE_PATH="${CMAKE_INSTALL_PREFIX}/bin/veyon-service"
	VEYON_SERVER_PATH="${CMAKE_INSTALL_PREFIX}/bin/veyon-server"
	VEYON_WORKER_PATH="${CMAKE_INSTALL_PREFIX}/bin/veyon-worker")
target_compile_definitions(veyon-input-helper PRIVATE ${VEYON_INPUT_HELPER_DEFINITIONS})

# setuid root and executable by everyone: the server and its workers run as the session user in
# Wayland sessions
install(TARGETS veyon-input-helper RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
	PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE SETUID
	GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)

if(WITH_TESTS)
	# never installed: device directory and trusted program from the environment, no privileges
	add_executable(veyon-input-helper-test input-block-helper.c)
	set_default_target_properties(veyon-input-helper-test)
	set_target_properties(veyon-input-helper-test PROPERTIES
		C_STANDARD 11
		C_STANDARD_REQUIRED ON
	)
	target_compile_definitions(veyon-input-helper-test PRIVATE ${VEYON_INPUT_HELPER_DEFINITIONS} VEYON_INPUT_HELPER_TEST)
endif()
