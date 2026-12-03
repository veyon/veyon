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
#include <QSslSocket>
#include <QStyleFactory>
#include <QStyleHints>
#include <QSysInfo>
#include <QToolTip>

#include "BuiltinFeatures.h"
#include "Configuration/LegacySecretMigration.h"
#include "FeatureManager.h"
#include "Filesystem.h"
#include "HostAddress.h"
#include "IpcClient.h"
#include "IpcServer.h"
#include "Logger.h"
#include "NetworkObjectDirectoryManager.h"
#include "PasswordDialog.h"
#include "PluginManager.h"
#include "SecretStore.h"
#include "TranslationLoader.h"
#include "UserGroupsBackendManager.h"
#include "VeyonConfiguration.h"
#include "VncConnection.h"
#include "platform/CoreFunctions.h"
#include "platform/Platform.h"
#include "platform/SessionFunctions.h"

#include <veyonconfig.h>


VeyonCore* VeyonCore::s_instance = nullptr;

// the only supported TLS backend of Qt 6 (05-tls.md, spike S8)
static constexpr auto TlsBackendName = QLatin1String("openssl");


VeyonCore::VeyonCore(QCoreApplication* application, Component component, const QString& appComponentName,
					 InitializationFlags flags) :
	QObject(application),
	m_filesystem(new Filesystem),
	m_config(nullptr),
	m_logger(nullptr),
	m_authenticationCredentials(nullptr),
	m_cryptoCore(nullptr),
	m_pluginManager(nullptr),
	m_platformObject(nullptr),
	m_platformPlugin(nullptr),
	m_builtinFeatures(nullptr),
	m_userGroupsBackendManager(nullptr),
	m_networkObjectDirectoryManager(nullptr),
	m_component(component),
	m_initializationFlags(flags),
	m_debugging(false)
{
	Q_ASSERT(application != nullptr);

	s_instance = this;

	initPlatformPlugin();

	initConfiguration();

	initSession();

	initLogging(appComponentName);

	initTlsBackend();

	initLocaleAndTranslation();

	initUi();

	initCryptoCore();

	initAuthenticationCredentials();

	initPlugins();

	// after loading the plugins, which declare most secret properties (03-secretstore-config.md §3a)
	migrateLegacySecrets();

	initManagers();

	initFeatures();

	initSystemInfo();

	Q_EMIT initialized(); // clazy:exclude=incorrect-emit
}



VeyonCore::~VeyonCore()
{
	vDebug();

	delete m_serviceIpcClient;
	m_serviceIpcClient = nullptr;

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

	delete m_pluginManager;
	m_pluginManager = nullptr;

	// after the plugins, which may use it while being destroyed; its own destructors may use it as
	// well (e.g. InputDeviceFunctions re-enabling input devices on Windows)
	delete m_platformObject;
	m_platformObject = nullptr;
	m_platformPlugin = nullptr;

	delete m_config;
	m_config = nullptr;

	delete m_filesystem;
	m_filesystem = nullptr;

	delete m_cryptoCore;
	m_cryptoCore = nullptr;

	s_instance = nullptr;
}



bool VeyonCore::connectToServiceIpc(IpcEndpointCredentials&& credentials)
{
	if (m_initializationFlags.testFlag(InitializationFlag::ServiceIpc) == false)
	{
		vCritical() << "refusing service IPC without the ServiceIpc initialization flag";
		return false;
	}

	if (m_serviceIpcClient)
	{
		return false;
	}

	auto client = new IpcClient(IpcProtocol::Role::SessionServer, quint32(sessionId()), this);
	if (sessionId() < 0 ||
		client->connectAndHandshake(IpcServer::serviceEndpointDirectory(), std::move(credentials)) == false)
	{
		delete client;
		return false;
	}

	m_serviceIpcClient = client;

	return true;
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
	m_pluginManager = new PluginManager(this);

	// part of veyon-core (WP25); still registered like a plugin, e.g. for its configuration page
	m_platformObject = Veyon::Platform::create(this);
	m_platformPlugin = qobject_cast<PlatformPluginInterface*>(m_platformObject);
	if (m_platformPlugin == nullptr)
	{
		qFatal("VeyonCore: no platform implementation available!");
	}

	m_pluginManager->registerExtraPluginInterface(m_platformObject);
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
			if (sessionId != Veyon::Platform::SessionFunctions::InvalidSessionId)
			{
				m_sessionId = sessionId;
			}
		}
	}
	else
	{
		m_sessionId = Veyon::Platform::SessionFunctions::DefaultSessionId;
	}
}


void VeyonCore::initConfiguration()
{
	m_config = new VeyonConfiguration();

	if (m_initializationFlags.testFlag(InitializationFlag::WritableConfiguration) == false)
	{
		return;
	}

	m_config->upgrade();

	if (QUuid(config().installationID()).isNull())
	{
		config().setInstallationID(QUuid::createUuid().toString(QUuid::WithoutBraces));
	}
}



void VeyonCore::initLogging(const QString& appComponentName)
{
	const auto currentSessionId = sessionId();

	if (currentSessionId != Veyon::Platform::SessionFunctions::DefaultSessionId)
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
	if (m_initializationFlags.testFlag(InitializationFlag::Translations) == false)
	{
		return;
	}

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
	if (m_initializationFlags.testFlag(InitializationFlag::Ui) == false)
	{
		return;
	}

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
	if (m_initializationFlags.testFlag(InitializationFlag::LegacyCrypto) == false)
	{
		return;
	}

	m_cryptoCore = new CryptoCore;
}



void VeyonCore::migrateLegacySecrets()
{
	// privileged processes with the SecretStore flag only; runs at every start (not only once) so
	// that legacy values re-applied by a GPO or configuration management are migrated again
	// (03-secretstore-config.md §4)
	if (SecretStore::isAvailable() == false)
	{
		return;
	}

	// fix or detect a directory pre-created by someone else before anything is written, i.e. at
	// the first service start already; the process starts anyway (the store then refuses all
	// operations)
	if (SecretStore::prepareStorage() == false)
	{
		vCritical() << "secret storage not usable - secrets are unavailable";
	}

	// decrypting legacy values needs the legacy crypto, replacing them a writable configuration
	if (m_cryptoCore == nullptr || m_initializationFlags.testFlag(InitializationFlag::WritableConfiguration) == false)
	{
		return;
	}

	VeyonConfiguration storedConfiguration;
	(void)Configuration::LegacySecretMigration::migrateStoredConfiguration(storedConfiguration, *m_config, *m_cryptoCore);
}



void VeyonCore::initAuthenticationCredentials()
{
	if (m_initializationFlags.testFlag(InitializationFlag::AuthenticationCredentials) == false)
	{
		return;
	}

	if (m_authenticationCredentials)
	{
		delete m_authenticationCredentials;
		m_authenticationCredentials = nullptr;
	}

	m_authenticationCredentials = new AuthenticationCredentials;
}



void VeyonCore::initPlugins()
{
	if (m_initializationFlags.testFlag(InitializationFlag::Plugins) == false)
	{
		return;
	}

	// load all plugins (the platform layer is part of veyon-core and registered already)
	m_pluginManager->loadPlugins();
	m_pluginManager->upgradePlugins();
}



void VeyonCore::initManagers()
{
	if (m_initializationFlags.testFlag(InitializationFlag::Managers) == false)
	{
		return;
	}

	m_userGroupsBackendManager = new UserGroupsBackendManager(this);
	m_networkObjectDirectoryManager = new NetworkObjectDirectoryManager(this);
}



void VeyonCore::initFeatures()
{
	if (m_initializationFlags.testFlag(InitializationFlag::Features) == false)
	{
		return;
	}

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



bool VeyonCore::isSecureTransport(const QIODevice* device)
{
	const auto sslSocket = qobject_cast<const QSslSocket*>(device);
	return sslSocket && sslSocket->isEncrypted();
}



bool VeyonCore::isTlsAvailable()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 1, 0)
	if (QSslSocket::activeBackend() != TlsBackendName)
	{
		return false;
	}
#endif
	return QSslSocket::supportsSsl();
}



void VeyonCore::initTlsBackend()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 1, 0)
	// Schannel is not supported (05-tls.md, spike S8)
	if (QSslSocket::activeBackend() != TlsBackendName &&
		QSslSocket::setActiveBackend(TlsBackendName) == false)
	{
		vWarning() << "tls: OpenSSL backend not available - TLS disabled; available backends:"
				   << QSslSocket::availableBackends();
		return;
	}
#endif

	if (isTlsAvailable())
	{
		vInfo() << "tls: backend" << TlsBackendName << "with" << QSslSocket::sslLibraryVersionString();
	}
	else
	{
		vWarning() << "tls: OpenSSL libraries not available - TLS disabled; built against"
				   << QSslSocket::sslLibraryBuildVersionString();
	}
}



void VeyonCore::initSystemInfo()
{
	vDebug() << versionString() << HostAddress::localFQDN()
			 << QSysInfo::kernelType() << QSysInfo::kernelVersion()
			 << QSysInfo::prettyProductName() << QSysInfo::productType() << QSysInfo::productVersion();
}
