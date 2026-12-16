include(BuildVeyonPlugin)

# certificate authority side of `veyon-cli tls` and of the configurator page "Connection security"
# (06-pki.md §12, 09-ui.md §2.3-§3); links veyon-pki-authority (capability boundary, 06-pki.md §1):
# loaded in veyon-cli and veyon-configurator only (PluginManager::isLoadableInComponent())
build_veyon_plugin(pki-authority
	NAME PkiAuthority
	SOURCES
	PkiAuthorityOperations.cpp
	PkiAuthorityOperations.h
	PkiAuthorityPlugin.cpp
	PkiAuthorityPlugin.h
	)

target_link_libraries(pki-authority PRIVATE veyon-pki-authority)
