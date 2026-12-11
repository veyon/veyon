// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>

#include "PkiEnrollmentClientService.h"
#include "ProcessHardening.h"
#include "TlsDefaultHostCertificate.h"
#include "TlsHostCredentialInstaller.h"
#include "VeyonConfiguration.h"
#include "VeyonServiceController.h"
#include "platform/Platform.h"
#include "platform/ServiceFunctions.h"
#include "veyonconfig.h"
#ifdef VEYON_WITH_PKI_SERVER
#include "PkiEnrollmentService.h"
#endif
#ifdef Q_OS_MACOS
#include "MacOSServerLauncher.h"
#endif

int main(int argc, char** argv)
{
#ifdef Q_OS_MACOS
	// veyon-service is also the helper which starts a session server in the GUI login session of a user
	if (MacOSServerLauncher::isHelperInvocation(argc, argv))
	{
		return MacOSServerLauncher::runHelper(argc, argv);
	}
#endif

	// no core dumps of the service holding secrets, also without systemd's LimitCORE=0 (02-ipc.md §1a.6);
	// the servers and workers inherit the limit and set it themselves as well
	if (ProcessHardening::disableCoreDumps() == false)
	{
		qWarning("veyon-service: failed to disable core dumps");
	}

	VeyonCore::setupApplicationParameters();

	QCoreApplication app(argc, argv);
	VeyonCore core(&app, VeyonCore::Component::Service, QStringLiteral("Service"),
				   VeyonCore::defaultInitialization() | VeyonCore::InitializationFlag::SecretStore);

	auto& serviceFunctions = core.platform().serviceFunctions();

	if (serviceFunctions.runAsService(VeyonServiceController::name(), [&]() {
		// before any session server asks for the host key via GetTlsHostKey (05-tls.md §2a); the
		// servers start without TLS credentials if this fails (Optional: plain only, Required: refused)
		(void)TlsDefaultHostCertificate::provision(VeyonCore::config());
		{
			// completes a certificate switch-over interrupted by a crash before any server starts
			// (06-pki.md §9 step 4)
			const auto lock = TlsHostCredentialInstaller::lock();
			if (lock)
			{
				(void)TlsHostCredentialInstaller::recover(VeyonCore::config());
			}
		}
		// obtains and renews a CA-issued host certificate once a trust bundle has been imported
		// (06-pki.md §10); the CA host issues its own certificate locally
		PkiEnrollmentClientService enrollmentClientService;
		enrollmentClientService.start();
#ifdef VEYON_WITH_PKI_SERVER
		// listens only on the CA host (06-pki.md §6)
		PkiEnrollmentService enrollmentService;
		enrollmentService.start();
#endif
		serviceFunctions.manageServerInstances();
	}))
	{
		return 0;
	}

	return -1;
}
