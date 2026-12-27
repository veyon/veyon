// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QGuiApplication>
#include <QProcess>
#include <QScreen>
#include <QWidget>

#include "CoreFunctions.h"
#include "LinuxSessionControl.h"
#include "LinuxSessionEnvironment.h"
#include "LinuxUserAccounts.h"
#include "LinuxUserProcess.h"
#include "Platform.h"
#include "UserFunctions.h"

#include <X11/XKBlib.h>
#include <X11/extensions/dpms.h>
#include <grp.h>
#include <unistd.h>

namespace Veyon::Platform {

class CoreFunctionsPrivate
{
public:
	CoreFunctionsPrivate();

	void disableScreenSaverWayland();
	void restoreScreenSaverSettingsWayland();

	int m_screenSaverTimeout{0};
	int m_screenSaverPreferBlanking{0};
	bool m_dpmsEnabled{false};
	unsigned short m_dpmsStandbyTimeout{0};
	unsigned short m_dpmsSuspendTimeout{0};
	unsigned short m_dpmsOffTimeout{0};

	// Wayland screen saver inhibition via DBus
	const bool m_isWaylandSession;
	unsigned m_waylandInhibitCookie{0};
};



// the X server of the session is only touched by a process displaying on it through Qt's xcb platform
// (never e.g. by tests with the offscreen platform, which would otherwise disable the screen saver or
// clear the key map of the developer's desktop, or by a Wayland client through XWayland)
static bool usesX11Display()
{
	return qobject_cast<QGuiApplication*>(QCoreApplication::instance()) &&
		QGuiApplication::platformName() == QLatin1String("xcb");
}



CoreFunctionsPrivate::CoreFunctionsPrivate() :
	m_isWaylandSession(qEnvironmentVariableIsSet("WAYLAND_DISPLAY"))
{
}



CoreFunctions::CoreFunctions() :
	d(std::make_unique<CoreFunctionsPrivate>())
{
}



CoreFunctions::~CoreFunctions() = default;



bool CoreFunctions::prepareSessionBusAccess()
{
	const auto currentUser = VeyonCore::platform().userFunctions().queryCurrentUserProperty(UserFunctions::UserProperty::LoginName);
	const auto uid = LinuxUserAccounts::userIdFromName(currentUser);
	if (uid > 0)
	{
		if (seteuid(uid) == 0)
		{
			return true;
		}

		vWarning() << "could not set effective UID - DBus calls on the session bus likely will fail";
	}
	else
	{
		vWarning() << "could not determine UID of current user - DBus calls on the session bus likely will fail";
	}

	return false;
}



bool CoreFunctions::applyConfiguration()
{
	return true;
}



void CoreFunctions::initNativeLoggingSystem(const QString& appName)
{
	Q_UNUSED(appName)
}



void CoreFunctions::writeToNativeLoggingSystem(const QString& message, Logger::LogLevel loglevel)
{
	Q_UNUSED(message)
	Q_UNUSED(loglevel)
}



void CoreFunctions::reboot()
{
	LinuxSessionControl::create().requestReboot();
}



void CoreFunctions::powerDown(bool installUpdates)
{
	Q_UNUSED(installUpdates)

	LinuxSessionControl::create().requestPowerOff();
}



void CoreFunctions::raiseWindow(QWidget* widget, bool stayOnTop)
{
	if (stayOnTop)
	{
		const auto isVisible = widget->isVisible();
		const auto isFullscreen = widget->isFullScreen();

		widget->setWindowFlag(Qt::WindowStaysOnTopHint, true);

		if (isFullscreen)
		{
			widget->showFullScreen();
		}
		else if (isVisible)
		{
			widget->show();
		}
	}

	widget->activateWindow();
	widget->raise();
}


void CoreFunctions::disableScreenSaver()
{
	// On Wayland use DBus-based inhibition
	if (d->m_isWaylandSession)
	{
		d->disableScreenSaverWayland();
		return;
	}

	if (usesX11Display() == false)
	{
		return;
	}

	auto display = XOpenDisplay(nullptr);
	if (display == nullptr)
	{
		vWarning() << "cannot open X display";
		return;
	}

	// query and disable screen saver
	int interval;
	int allowExposures;
	XGetScreenSaver(display, &d->m_screenSaverTimeout, &interval, &d->m_screenSaverPreferBlanking, &allowExposures);
	XSetScreenSaver(display, 0, interval, 0, allowExposures);

	// query and disable DPMS
	int dummy;
	if (DPMSQueryExtension(display, &dummy, &dummy))
	{
		CARD16 powerLevel;
		BOOL state;
		if (DPMSInfo(display, &powerLevel, &state) && state)
		{
			d->m_dpmsEnabled = true;
			DPMSDisable(display);
		}
		else
		{
			d->m_dpmsEnabled = false;
		}

		DPMSGetTimeouts(display, &d->m_dpmsStandbyTimeout, &d->m_dpmsSuspendTimeout, &d->m_dpmsOffTimeout);
		DPMSSetTimeouts(display, 0, 0, 0);
	}
	else if (qEnvironmentVariableIsSet("XRDP_SESSION") == false)
	{
		vWarning() << "DPMS extension not supported!";
	}

	XFlush(display);
	XCloseDisplay(display);
}



void CoreFunctions::restoreScreenSaverSettings()
{
	// On Wayland use DBus-based restoration
	if (d->m_isWaylandSession)
	{
		d->restoreScreenSaverSettingsWayland();
		return;
	}

	if (usesX11Display() == false)
	{
		return;
	}

	auto display = XOpenDisplay(nullptr);
	if (display == nullptr)
	{
		vWarning() << "cannot open X display";
		return;
	}

	// restore screensaver settings
	int timeout;
	int interval;
	int preferBlanking;
	int allowExposures;
	XGetScreenSaver(display, &timeout, &interval, &preferBlanking, &allowExposures);
	XSetScreenSaver(display, d->m_screenSaverTimeout, interval, d->m_screenSaverPreferBlanking, allowExposures);

	// restore DPMS settings
	int dummy;
	if (DPMSQueryExtension(display, &dummy, &dummy))
	{
		if (d->m_dpmsEnabled)
		{
			DPMSEnable(display);
		}

		DPMSSetTimeouts(display, d->m_dpmsStandbyTimeout, d->m_dpmsSuspendTimeout, d->m_dpmsOffTimeout);
	}

	XFlush(display);
	XCloseDisplay(display);
}



void CoreFunctionsPrivate::disableScreenSaverWayland()
{
	// Try org.freedesktop.portal.Inhibit first (xdg-desktop-portal, works on all DEs)
	const auto appName = QCoreApplication::applicationName();

	QDBusMessage inhibitPortal = QDBusMessage::createMethodCall(
		QStringLiteral("org.freedesktop.portal.Desktop"),
		QStringLiteral("/org/freedesktop/portal/desktop"),
		QStringLiteral("org.freedesktop.portal.Inhibit"),
		QStringLiteral("Inhibit"));
	inhibitPortal.setArguments({QVariant::fromValue(QDBusObjectPath(QStringLiteral("/"))),
								QVariant::fromValue(appName),
								QVariant::fromValue(QStringLiteral("remote-desktop")),
								QVariant::fromValue(QVariantMap{})});
	QDBusMessage reply = QDBusConnection::sessionBus().call(inhibitPortal, QDBus::BlockWithGui, 2000);

	if (reply.type() == QDBusMessage::ReplyMessage)
	{
		m_waylandInhibitCookie = reply.arguments().value(0).toUInt();
		vDebug() << "Screen saver inhibited via portal, cookie:" << m_waylandInhibitCookie;
		return;
	}

	vDebug() << "Portal Inhibit not available, trying org.freedesktop.ScreenSaver";

	// Fallback: org.freedesktop.ScreenSaver (older DEs)
	QDBusMessage inhibitFreeDesktop = QDBusMessage::createMethodCall(
		QStringLiteral("org.freedesktop.ScreenSaver"),
		QStringLiteral("/ScreenSaver"),
		QStringLiteral("org.freedesktop.ScreenSaver"),
		QStringLiteral("Inhibit"));
	inhibitFreeDesktop.setArguments({QVariant::fromValue(appName),
									 QVariant::fromValue(QStringLiteral("Veyon remote desktop session"))});
	QDBusMessage reply2 = QDBusConnection::sessionBus().call(inhibitFreeDesktop, QDBus::BlockWithGui, 2000);

	if (reply2.type() == QDBusMessage::ReplyMessage)
	{
		m_waylandInhibitCookie = reply2.arguments().value(0).toUInt();
		vDebug() << "Screen saver inhibited via org.freedesktop.ScreenSaver, cookie:" << m_waylandInhibitCookie;
		return;
	}

	vWarning() << "Could not inhibit screen saver on Wayland - no portal or DBus interface available";
}



void CoreFunctionsPrivate::restoreScreenSaverSettingsWayland()
{
	if (m_waylandInhibitCookie == 0)
	{
		return;
	}

	// Try portal UnInhibit first
	QDBusMessage unInhibitPortal = QDBusMessage::createMethodCall(
		QStringLiteral("org.freedesktop.portal.Desktop"),
		QStringLiteral("/org/freedesktop/portal/desktop"),
		QStringLiteral("org.freedesktop.portal.Inhibit"),
		QStringLiteral("UnInhibit"));
	unInhibitPortal.setArguments({QVariant::fromValue(m_waylandInhibitCookie)});
	QDBusMessage reply = QDBusConnection::sessionBus().call(unInhibitPortal, QDBus::BlockWithGui, 2000);

	if (reply.type() == QDBusMessage::ReplyMessage || reply.type() == QDBusMessage::ErrorMessage)
	{
		vDebug() << "Screen saver restored via portal";
		m_waylandInhibitCookie = 0;
		return;
	}

	// Fallback: org.freedesktop.ScreenSaver UnInhibit
	QDBusMessage unInhibitFreeDesktop = QDBusMessage::createMethodCall(
		QStringLiteral("org.freedesktop.ScreenSaver"),
		QStringLiteral("/ScreenSaver"),
		QStringLiteral("org.freedesktop.ScreenSaver"),
		QStringLiteral("UnInhibit"));
	unInhibitFreeDesktop.setArguments({QVariant::fromValue(m_waylandInhibitCookie)});
	QDBusConnection::sessionBus().call(unInhibitFreeDesktop, QDBus::BlockWithGui, 2000);

	m_waylandInhibitCookie = 0;
	vDebug() << "Screen saver restored via org.freedesktop.ScreenSaver";
}



void CoreFunctions::setSystemUiState(bool enabled)
{
	Q_UNUSED(enabled)
}



QString CoreFunctions::activeDesktopName()
{
	return QString();
}



bool CoreFunctions::isRunningAsAdmin() const
{
	return getuid() == 0 || geteuid() == 0;
}



bool CoreFunctions::runProgramAsAdmin(const QString& program, const QStringList& parameters)
{
	const auto commandLine = QStringList(program) + parameters;

	return QProcess::execute(QStringLiteral("pkexec"), commandLine) == 0;
}



bool CoreFunctions::runProgramAsUser(const QString& program, const QStringList& parameters,
									 const QString& username, const QString& desktop,
									 const QByteArray& stdInData)
{
	Q_UNUSED(desktop);

	const auto uid = LinuxUserAccounts::userIdFromName(username);
	if (uid == LinuxUserAccounts::InvalidUserId)
	{
		vCritical() << "failed to resolve uid from username" << username;
		return false;
	}

	const auto gid = LinuxUserAccounts::userGroupIdFromName(username);
	if (gid == LinuxUserAccounts::InvalidGroupId)
	{
		vCritical() << "failed to resolve gid from username" << username;
		return false;
	}

	const auto adjustChildProcessPrivileges = [uid, gid]() {
		// the program of the user gets no descriptors of this (possibly privileged) process, such
		// as the sockets of the VNC server
		LinuxUserProcess::closeInheritedDescriptorsOnExec();

		const auto isRoot = getuid() == 0 || geteuid() == 0;
		if (setgroups(0, nullptr) != 0 && isRoot)
		{
			qFatal("Could not drop all supplementary groups for child process!");
		}
		if (setgid(gid) != 0 && isRoot)
		{
			qFatal("Could not set GID for child process!");
		}
		if (setuid(uid) != 0 && isRoot)
		{
			qFatal("Could not set UID for child process!");
		}
	};

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	auto process = new QProcess;
	process->setChildProcessModifier(adjustChildProcessPrivileges);
#else
	class UserProcess : public QProcess // clazy:exclude=missing-qobject-macro
	{
	public:
		explicit UserProcess(const std::function<void()>& modifier, QObject* parent = nullptr) :
			QProcess(parent),
			m_modifier(modifier)
		{
		}

		void setupChildProcess() override
		{
			m_modifier();
		}

	private:
		const std::function<void()> m_modifier;
	};

	auto process = new UserProcess(adjustChildProcessPrivileges);
#endif

	// nobody reads the output, and everything the program starts inherits it (e.g. a URL handler
	// opened by a one-shot feature worker): output pipes are closed when the program or this
	// process exits, so later writes would kill such processes with SIGPIPE
	process->setStandardOutputFile(QProcess::nullDevice());
	process->setStandardErrorFile(QProcess::nullDevice());
	// the environment of the session, which a root server doesn't run with (security review S1)
	process->setProcessEnvironment(LinuxSessionEnvironment::sessionEnvironment());

	if (stdInData.isEmpty() == false)
	{
		QObject::connect(process, &QProcess::started, [=]() {
			process->write(stdInData);
			process->closeWriteChannel();
		});
	}

	QObject::connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), &QProcess::deleteLater);
	process->start(program, parameters);

	return true;
}



QString CoreFunctions::genericUrlHandler() const
{
	return QStringLiteral("xdg-open");
}



QString CoreFunctions::queryDisplayDeviceName(const QScreen& screen) const
{
	QStringList nameParts;
	nameParts.append(screen.manufacturer());
	nameParts.append(screen.model());
	nameParts.removeAll({});
	if (nameParts.isEmpty())
	{
		return screen.name();
	}

	return QStringLiteral("%1 [%2]").arg(nameParts.join(QLatin1Char(' ')), screen.name());
}



QString CoreFunctions::getApplicationName(ProcessId processId) const
{
	QFile file(QStringLiteral("/proc/%1/comm").arg(processId));
	if (file.open(QFile::ReadOnly))
	{
		return QString::fromUtf8(file.readAll().trimmed());
	}

	return {};
}

} // namespace Veyon::Platform
