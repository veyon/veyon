include(BuildVeyonPlugin)

build_veyon_plugin(pki
	NAME Pki
	SOURCES
	ConnectionSecurityPage.cpp
	ConnectionSecurityPage.h
	ConnectionSecurityPage.ui
	ConnectionSecurityStatus.cpp
	ConnectionSecurityStatus.h
	HardenDialog.cpp
	HardenDialog.h
	PinCollectDialog.cpp
	PinCollectDialog.h
	PinCollectDialog.ui
	PinCollectModel.cpp
	PinCollectModel.h
	PinCollectTargets.cpp
	PinCollectTargets.h
	PinEntryDialog.cpp
	PinEntryDialog.h
	PinEntryDialog.ui
	PkiPlugin.cpp
	PkiPlugin.h
	pki.qrc
	)
