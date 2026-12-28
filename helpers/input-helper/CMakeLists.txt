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

# Nothing rewrites the installed file (no runtime path to adjust for a program which uses no
# library of Veyon): the kernel clears the setuid bit of a file written to by an unprivileged
# user, i.e. when the project is installed into a staging directory for packaging.
set_target_properties(veyon-input-helper PROPERTIES SKIP_BUILD_RPATH ON INSTALL_RPATH "" INSTALL_RPATH_USE_LINK_PATH OFF)

# setuid root and executable by everyone: the server and its workers run as the session user in
# Wayland sessions; next to the programs it serves and is started by (build_veyon_application())
install(TARGETS veyon-input-helper RUNTIME DESTINATION bin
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
