// SPDX-FileCopyrightText: 2006-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDir>
#include <QGroupBox>
#include <QJsonDocument>
#include <QLabel>
#include <QLibraryInfo>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStyleFactory>
#include <QStyleHints>
#include <QSysInfo>
#include <QToolTip>

#ifdef Q_OS_MACOS
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <array>
#include <climits>
#include <crt_externs.h>
#include <cstdlib>
#include <mach-o/dyld.h>
#include <openssl/crypto.h>
#include <openssl/provider.h>
#endif

#include "BuiltinFeatures.h"
#include "FeatureManager.h"
#include "Filesystem.h"
#include "HostAddress.h"
#include "Logger.h"
#include "NetworkObjectDirectoryManager.h"
#include "PasswordDialog.h"
#include "PlatformCoreFunctions.h"
#include "PlatformPluginManager.h"
#include "PlatformSessionFunctions.h"
#include "PluginManager.h"
#include "TranslationLoader.h"
#include "UserGroupsBackendManager.h"
#include "VeyonConfiguration.h"
#include "VncConnection.h"

#include <veyonconfig.h>


VeyonCore* VeyonCore::s_instance = nullptr;

#ifdef Q_OS_MACOS
namespace {

// resolved path of the running program (available before the application object exists)
QString macExecutableFilePath()
{
	std::array<char, PATH_MAX> path{};
	std::array<char, PATH_MAX> resolvedPath{};
	auto size = uint32_t(path.size());
	if (_NSGetExecutablePath(path.data(), &size) != 0 || realpath(path.data(), resolvedPath.data()) == nullptr)
	{
		return {};
	}

	return QString::fromLocal8Bit(resolvedPath.data());
}

// path of Contents/ if the running program is part of an application bundle
QString macBundleContentsPath()
{
	const auto executable = macExecutableFilePath();
	if (executable.isEmpty())
	{
		return {};
	}

	QDir contentsDir(QFileInfo(executable).absolutePath());
	if (contentsDir.dirName() != QLatin1String("MacOS") || contentsDir.cdUp() == false ||
		contentsDir.dirName() != QLatin1String("Contents"))
	{
		return {};
	}

	return contentsDir.absolutePath();
}

// The server is started by launchd in the session of the user and inherits (as do its workers) every variable the
// user has set in the launchd domain of the session ("launchctl setenv"). Many variables make Qt, QCA, OpenSSL,
// OpenLDAP or dyld load other code or configuration or change their behaviour in a way which stops the program
// or the screen lock from working (QT_QPA_PLATFORM, QT_QPA_GENERIC_PLUGINS, QT_FATAL_WARNINGS, QT_SCALE_FACTOR,
// QCA_PLUGIN_PATH, OPENSSL_CONF, SSL_CERT_FILE, LDAPTLS_REQCERT ...). Nothing sets such variables on purpose for
// these programs, so all of them are dropped by prefix rather than by a list which had to follow every library
// release. The programs a user starts himself (Master, Configurator, CLI) keep their environment like on the
// other platforms - there it is the user's own program and e.g. QT_SCALE_FACTOR or QT_QPA_PLATFORM are legitimate.
// The service runs in the system domain, whose variables only an administrator can set.
// dyld has evaluated its variables already when this code runs, so dropping them only protects child processes.
void sanitizeSessionEnvironment()
{
	static constexpr std::array programs{"veyon-server", "veyon-worker"};
	static constexpr std::array prefixes{"QT_", "QML", "QSG_", "QV4_", "QCA_", "OPENSSL_", "SSL_", "LDAP", "DYLD_"};

	const auto program = QFileInfo(macExecutableFilePath()).fileName();
	if (std::none_of(programs.cbegin(), programs.cend(),
					 [&program](const char* name) { return program == QLatin1String(name); }))
	{
		return;
	}

	// unsetenv() modifies the array, so collect the names first
	QByteArrayList names;
	const auto environment = _NSGetEnviron();
	for (auto variable = environment ? *environment : nullptr; variable && *variable; ++variable)
	{
		const QByteArray entry(*variable);
		const auto separator = entry.indexOf('=');
		if (separator > 0 &&
			std::any_of(prefixes.cbegin(), prefixes.cend(),
						[&entry](const char* prefix) { return entry.startsWith(prefix); }))
		{
			names.append(entry.left(separator));
		}
	}

	for (const auto& name : std::as_const(names))
	{
		qunsetenv(name.constData());
	}
}

// Makes a program which is part of an application bundle use the code shipped in the bundle only. Has to happen
// before OpenSSL is used for the first time, i.e. before Qt and QCA are initialized.
void setupBundleEnvironment()
{
	const auto contentsPath = macBundleContentsPath();
	if (contentsPath.isEmpty())
	{
		return;
	}

	// before anything below sets a variable (QCA_NO_PLUGINS) on purpose
	sanitizeSessionEnvironment();

	// The OpenSSL library still refers to the configuration file and the module directory of the installation it
	// has been built in (e.g. below /opt/homebrew). Neither exists on the target computers by default and both
	// may be writable by ordinary users, so never read them: OpenSSL runs with its built-in defaults and only
	// loads the providers shipped in the bundle.
	if (QDir(contentsPath + QStringLiteral("/Frameworks")).entryList({QStringLiteral("libcrypto*.dylib")}).isEmpty() == false)
	{
		OPENSSL_init_crypto(OPENSSL_INIT_NO_LOAD_CONFIG, nullptr);
		OSSL_PROVIDER_set_default_search_path(nullptr, QFile::encodeName(contentsPath + QStringLiteral("/Frameworks/ossl-modules")).constData());
	}

	// QCA must not scan its plugin directories if the bundle ships the plugin (see CryptoCore). QCA evaluates the
	// variable on every scan, so it stays set and is inherited by child processes.
	if (QFileInfo::exists(contentsPath + QStringLiteral("/PlugIns/crypto/libqca-ossl.dylib")))
	{
		qputenv("QCA_NO_PLUGINS", "1");
	}

	// Qt plugins are loaded from the bundle only (see the constructor of VeyonCore). QGuiApplication loads the
	// platform plugin in its constructor already, so plugin directories from the environment have to be gone
	// before: programs started by launchd inherit whatever the user has set in the launchd domain of the session.
	if (QFileInfo(contentsPath + QStringLiteral("/PlugIns")).isDir())
	{
		qunsetenv("QT_PLUGIN_PATH");
		qunsetenv("QT_QPA_PLATFORM_PLUGIN_PATH");
	}
}

}
#endif


VeyonCore::VeyonCore(QCoreApplication* application, Component component, const QString& appComponentName) :
	QObject(application),
	m_filesystem(new Filesystem),
	m_config(nullptr),
	m_logger(nullptr),
	m_authenticationCredentials(nullptr),
	m_cryptoCore(nullptr),
	m_pluginManager(nullptr),
	m_platformPluginManager(nullptr),
	m_platformPlugin(nullptr),
	m_builtinFeatures(nullptr),
	m_userGroupsBackendManager(nullptr),
	m_networkObjectDirectoryManager(nullptr),
	m_component(component),
	m_debugging(false)
{
	Q_ASSERT(application != nullptr);

	s_instance = this;

#ifdef Q_OS_MACOS
	// inside an application bundle load Qt plugins from the bundle only, whatever QT_PLUGIN_PATH says
	if (const auto contentsPath = macBundleContentsPath();
		contentsPath.isEmpty() == false && QFileInfo(contentsPath + QStringLiteral("/PlugIns")).isDir())
	{
		QCoreApplication::setLibraryPaths({contentsPath + QStringLiteral("/PlugIns")});
	}
#endif

	initPlatformPlugin();

	initConfiguration();

	initSession();

	initLogging(appComponentName);

	initLocaleAndTranslation();

	initUi();

	initCryptoCore();

	initAuthenticationCredentials();

	initPlugins();

	initManagers();

	initFeatures();

	initSystemInfo();

	Q_EMIT initialized(); // clazy:exclude=incorrect-emit
}



VeyonCore::~VeyonCore()
{
	vDebug();

	delete m_featureManager;
	m_featureManager = nullptr;

	delete m_builtinFeatures;
	m_builtinFeatures = nullptr;

	delete m_userGroupsBackendManager;
	m_userGroupsBackendManager = nullptr;

	delete m_authenticationCredentials;
	m_authenticationCredentials = nullptr;

	delete m_logger;
	m_logger = nullptr;

	delete m_platformPluginManager;
	m_platformPluginManager = nullptr;

	delete m_pluginManager;
	m_pluginManager = nullptr;

	delete m_config;
	m_config = nullptr;

	delete m_filesystem;
	m_filesystem = nullptr;

	delete m_cryptoCore;
	m_cryptoCore = nullptr;

	s_instance = nullptr;
}



VeyonCore* VeyonCore::instance()
{
	return s_instance;
}



QString VeyonCore::versionString()
{
	return QStringLiteral(VEYON_VERSION);
}



QString VeyonCore::pluginDir()
{
	return QStringLiteral(VEYON_PLUGIN_DIR);
}



QString VeyonCore::translationsDirectory()
{
	return QCoreApplication::applicationDirPath() + QDir::separator() + QStringLiteral(VEYON_TRANSLATIONS_DIR);
}



QString VeyonCore::qtTranslationsDirectory()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	const auto path = QLibraryInfo::path(QLibraryInfo::TranslationsPath);
#else
	const auto path = QLibraryInfo::location(QLibraryInfo::TranslationsPath);
#endif
	if (QDir{path}.exists())
	{
		return path;
	}

	return translationsDirectory();
}



QString VeyonCore::executableSuffix()
{
	return QStringLiteral(VEYON_EXECUTABLE_SUFFIX); // clazy:exclude=empty-qstringliteral
}



QString VeyonCore::sharedLibrarySuffix()
{
	return QStringLiteral(VEYON_SHARED_LIBRARY_SUFFIX);
}



QString VeyonCore::applicationsDirectory()
{
	return QStringLiteral(CMAKE_INSTALL_PREFIX "/share/applications");
}



QString VeyonCore::sessionIdEnvironmentVariable()
{
	return QStringLiteral("VEYON_SESSION_ID");
}



void VeyonCore::setupApplicationParameters()
{
#ifdef Q_OS_MACOS
	setupBundleEnvironment();

	// Nothing sets these variables on purpose on macOS: the session is always determined by the platform plugin
	// and workers are always started directly. The server however inherits the variables of the launchd domain of
	// the session, which every process of the user can change.
	qunsetenv(sessionIdEnvironmentVariable().toLatin1().constData());
	qunsetenv("VEYON_VALGRIND_WORKERS");
#endif

	QCoreApplication::setOrganizationName(QStringLiteral("Veyon Solutions"));
	QCoreApplication::setOrganizationDomain(QStringLiteral("veyon.io"));
	QCoreApplication::setApplicationName(QStringLiteral("Veyon"));

	QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
	QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif
}



bool VeyonCore::initAuthentication()
{
	switch (config().authenticationMethod())
	{
	case AuthenticationMethod::LogonAuthentication: return initLogonAuthentication();
	case AuthenticationMethod::KeyFileAuthentication: return initKeyFileAuthentication();
	}

	return false;
}



bool VeyonCore::useDarkMode()
{
	const auto colorScheme = config().uiColorScheme();

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
	if (colorScheme == UiColorScheme::System &&
		QGuiApplication::styleHints() &&
		QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark)
	{
		return true;
	}
#endif

	if (colorScheme == UiColorScheme::Dark)
	{
		return true;
	}

	return false;
}



bool VeyonCore::isDebugging()
{
	return s_instance && s_instance->m_debugging;
}



QByteArray VeyonCore::shortenFuncinfo(const QByteArray& info)
{
	const auto funcinfo = cleanupFuncinfo(info);

	if (isDebugging())
	{
		return funcinfo + QByteArrayLiteral("():");
	}

	return funcinfo.split(':').first() + QByteArrayLiteral(":");
}



// taken from qtbase/src/corelib/global/qlogging.cpp

QByteArray VeyonCore::cleanupFuncinfo(QByteArray info)
{
	// Strip the function info down to the base function name
	// note that this throws away the template definitions,
	// the parameter types (overloads) and any const/volatile qualifiers.

	if (info.isEmpty())
		return info;

	int pos;

	// Skip trailing [with XXX] for templates (gcc), but make
	// sure to not affect Objective-C message names.
	pos = info.size() - 1;
	if (info.endsWith(']') && !(info.startsWith('+') || info.startsWith('-')))
	{
		while (--pos)
		{
			if (info.at(pos) == '[')
				info.truncate(pos);
		}
	}

	// operator names with '(', ')', '<', '>' in it
	static const char operator_call[] = "operator()";
	static const char operator_lessThan[] = "operator<";
	static const char operator_greaterThan[] = "operator>";
	static const char operator_lessThanEqual[] = "operator<=";
	static const char operator_greaterThanEqual[] = "operator>=";

	// canonize operator names
	info.replace("operator ", "operator");

	// remove argument list
	Q_FOREVER
	{
		int parencount = 0;
		pos = info.lastIndexOf(')');
		if (pos == -1)
		{
			// Don't know how to parse this function name
			return info;
		}

		// find the beginning of the argument list
		--pos;
		++parencount;
		while (pos && parencount)
		{
			if (info.at(pos) == ')')
				++parencount;
			else if (info.at(pos) == '(')
				--parencount;
			--pos;
		}
		if (parencount != 0)
			return info;

		info.truncate(++pos);

		if (info.at(pos - 1) == ')')
		{
			if (info.indexOf(operator_call) == pos - (int)strlen(operator_call))
				break;

			// this function returns a pointer to a function
			// and we matched the arguments of the return type's parameter list
			// try again
			info.remove(0, info.indexOf('('));
			info.chop(1);
			continue;
		}
		else
		{
			break;
		}
	}

	// find the beginning of the function name
	int parencount = 0;
	int templatecount = 0;
	--pos;

	// make sure special characters in operator names are kept
	if (pos > -1)
	{
		switch (info.at(pos))
		{
		case ')':
			if (info.indexOf(operator_call) == pos - (int)strlen(operator_call) + 1)
				pos -= 2;
			break;
		case '<':
			if (info.indexOf(operator_lessThan) == pos - (int)strlen(operator_lessThan) + 1)
				--pos;
			break;
		case '>':
			if (info.indexOf(operator_greaterThan) == pos - (int)strlen(operator_greaterThan) + 1)
				--pos;
			break;
		case '=':
		{
			int operatorLength = (int)strlen(operator_lessThanEqual);
			if (info.indexOf(operator_lessThanEqual) == pos - operatorLength + 1)
				pos -= 2;
			else if (info.indexOf(operator_greaterThanEqual) == pos - operatorLength + 1)
				pos -= 2;
			break;
		}
		default:
			break;
		}
	}

	while (pos > -1)
	{
		if (parencount < 0 || templatecount < 0)
			return info;

		char c = info.at(pos);
		if (c == ')')
			++parencount;
		else if (c == '(')
			--parencount;
		else if (c == '>')
			++templatecount;
		else if (c == '<')
			--templatecount;
		else if (c == ' ' && templatecount == 0 && parencount == 0)
			break;

		--pos;
	}
	info = info.mid(pos + 1);

	// remove trailing '*', '&' that are part of the return argument
	while ((info.at(0) == '*') || (info.at(0) == '&'))
		info = info.mid(1);

	// we have the full function name now.
	// clean up the templates
	while ((pos = info.lastIndexOf('>')) != -1)
	{
		if (!info.contains('<'))
			break;

		// find the matching close
		int end = pos;
		templatecount = 1;
		--pos;
		while (pos && templatecount)
		{
			char c = info.at(pos);
			if (c == '>')
				++templatecount;
			else if (c == '<')
				--templatecount;
			--pos;
		}
		++pos;
		info.remove(pos, end - pos + 1);
	}

	return info;
}



QString VeyonCore::stripDomain(const QString& username)
{
	// remove the domain part of username (e.g. "EXAMPLE.COM\Teacher" -> "Teacher")
	int domainSeparator = username.indexOf(QLatin1Char('\\'));
	if (domainSeparator >= 0)
	{
		return username.mid(domainSeparator + 1);
	}

	return username;
}



QString VeyonCore::stringify(const QVariantMap& map)
{
	return QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(map)).toJson(QJsonDocument::Compact));
}



QString VeyonCore::screenName(const QScreen& screen, int index)
{
	auto screenName = tr("Screen %1").arg(index);

	const auto displayDeviceName = platform().coreFunctions().queryDisplayDeviceName(screen);
	if (displayDeviceName.isEmpty() == false)
	{
		screenName.append(QStringLiteral(" – %1").arg(displayDeviceName));
	}

	return screenName;
}



bool VeyonCore::isAuthenticationKeyNameValid(const QString& authKeyName)
{
	static const QRegularExpression keyNameRX{QStringLiteral("^[\\w-]+$")};
	return keyNameRX.match(authKeyName).hasMatch();
}



int VeyonCore::exec()
{
	Q_EMIT applicationLoaded();

	vDebug() << "Running";

	const auto result = QCoreApplication::instance()->exec();

	vDebug() << "Exit";

	Q_EMIT exited();

	return result;
}



void VeyonCore::initPlatformPlugin()
{
	// initialize plugin manager and load platform plugins first
	m_pluginManager = new PluginManager(this);
	m_pluginManager->loadPlatformPlugins();

	// initialize platform plugin manager and initialize used platform plugin
	m_platformPluginManager = new PlatformPluginManager(*m_pluginManager);
	m_platformPlugin = m_platformPluginManager->platformPlugin();
}



void VeyonCore::initSession()
{
	if (component() != Component::Service && config().multiSessionModeEnabled())
	{
		const auto systemEnv = QProcessEnvironment::systemEnvironment();
		if (systemEnv.contains(sessionIdEnvironmentVariable()))
		{
			m_sessionId = systemEnv.value(sessionIdEnvironmentVariable()).toInt();
		}
		else
		{
			const auto sessionId = platform().sessionFunctions().currentSessionId();
			if (sessionId != PlatformSessionFunctions::InvalidSessionId)
			{
				m_sessionId = sessionId;
			}
		}
	}
	else
	{
		m_sessionId = PlatformSessionFunctions::DefaultSessionId;
	}
}


void VeyonCore::initConfiguration()
{
	m_config = new VeyonConfiguration();
	m_config->upgrade();

	if (QUuid(config().installationID()).isNull())
	{
		config().setInstallationID(QUuid::createUuid().toString(QUuid::WithoutBraces));
	}
}



void VeyonCore::initLogging(const QString& appComponentName)
{
	const auto currentSessionId = sessionId();

	if (currentSessionId != PlatformSessionFunctions::DefaultSessionId)
	{
		m_logger = new Logger(QStringLiteral("%1-%2").arg(appComponentName).arg(currentSessionId));
	}
	else
	{
		m_logger = new Logger(appComponentName);
	}

	m_debugging = (m_logger->logLevel() >= Logger::LogLevel::Debug);

	VncConnection::initLogging(isDebugging());
}



void VeyonCore::initLocaleAndTranslation()
{
	if (TranslationLoader::load(QStringLiteral("qtbase")) == false)
	{
		TranslationLoader::load(QStringLiteral("qt"));
	}

	TranslationLoader::load(QStringLiteral("veyon"));

	const auto app = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
	if (app)
	{
		QGuiApplication::setLayoutDirection(QLocale{}.textDirection());
	}
}



void VeyonCore::initUi()
{
	auto app = qobject_cast<QApplication*>(QCoreApplication::instance());
	if (app)
	{
		if (m_config->uiStyle() == UiStyle::Fusion)
		{
			app->setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
		}

		app->setStyleSheet(QStringLiteral(
			"QToolButton:checked {background-color:#88ddff;}"
			"QToolTip {padding:5px; border:0px;}"));

		auto toolTipPalette = QToolTip::palette();
		static const char* toolTipBackgroundColor = "#198cb3";
		toolTipPalette.setColor(QPalette::Window, toolTipBackgroundColor);
		toolTipPalette.setColor(QPalette::ToolTipBase, toolTipBackgroundColor);
		toolTipPalette.setColor(QPalette::ToolTipText, Qt::white);
		QToolTip::setPalette(toolTipPalette);

#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
		switch (config().uiColorScheme())
		{
		case UiColorScheme::Dark:
			QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Dark);
			break;
		case UiColorScheme::Light:
			QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Light);
			break;
		default:
			break;
		}
#endif
	}
}



void VeyonCore::initCryptoCore()
{
	m_cryptoCore = new CryptoCore;
}



void VeyonCore::initAuthenticationCredentials()
{
	if (m_authenticationCredentials)
	{
		delete m_authenticationCredentials;
		m_authenticationCredentials = nullptr;
	}

	m_authenticationCredentials = new AuthenticationCredentials;
}



void VeyonCore::initPlugins()
{
	// load all other (non-platform) plugins
	m_pluginManager->loadPlugins();
	m_pluginManager->upgradePlugins();
}



void VeyonCore::initManagers()
{
	m_userGroupsBackendManager = new UserGroupsBackendManager(this);
	m_networkObjectDirectoryManager = new NetworkObjectDirectoryManager(this);
}



void VeyonCore::initFeatures()
{
	m_builtinFeatures = new BuiltinFeatures();
	m_featureManager = new FeatureManager(this);
}



bool VeyonCore::initLogonAuthentication()
{
	if (qobject_cast<QApplication*>(QCoreApplication::instance()))
	{
		PasswordDialog dlg(QApplication::activeWindow());
		if (dlg.exec() &&
			dlg.credentials().hasCredentials(AuthenticationCredentials::Type::UserLogon))
		{
			m_authenticationCredentials->setLogonUsername(dlg.username());
			m_authenticationCredentials->setLogonPassword(dlg.password());

			return true;
		}
	}

	return false;
}



bool VeyonCore::initKeyFileAuthentication()
{
	auto authKeyName = QProcessEnvironment::systemEnvironment().value(QStringLiteral("VEYON_AUTH_KEY_NAME"));

	if (authKeyName.isEmpty() == false)
	{
		if (isAuthenticationKeyNameValid(authKeyName) &&
			m_authenticationCredentials->loadPrivateKey(VeyonCore::filesystem().privateKeyPath(authKeyName)))
		{
			m_authenticationCredentials->setAuthenticationKeyName(authKeyName);
			return true;
		}
	}
	else
	{
		// try to auto-detect private key file by searching for readable file
		const auto privateKeyBaseDir = VeyonCore::filesystem().expandPath(VeyonCore::config().privateKeyBaseDir());
		const auto privateKeyDirs = QDir(privateKeyBaseDir).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);

		for (const auto& privateKeyDir : privateKeyDirs)
		{
			if (m_authenticationCredentials->loadPrivateKey(VeyonCore::filesystem().privateKeyPath(privateKeyDir)))
			{
				m_authenticationCredentials->setAuthenticationKeyName(privateKeyDir);
				return true;
			}
		}
	}

	return false;
}



void VeyonCore::initSystemInfo()
{
	vDebug() << versionString() << HostAddress::localFQDN()
			 << QSysInfo::kernelType() << QSysInfo::kernelVersion()
			 << QSysInfo::prettyProductName() << QSysInfo::productType() << QSysInfo::productVersion();
}
