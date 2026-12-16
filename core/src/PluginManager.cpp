// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QMutex>
#include <QPluginLoader>

#include "Configuration/SecretPropertyRegistry.h"
#include "Logger.h"
#include "PluginManager.h"
#include "VeyonConfiguration.h"

#include <algorithm>
#include <veyonconfig.h>

#if defined(Q_OS_WIN)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace {

// plugin files which failed to load, so that each one is logged only once per process
QMutex incompatiblePluginFilesMutex;
QStringList incompatiblePluginFilesList;

}

PluginManager::PluginManager(QObject* parent) :
	QObject(parent),
	m_pluginInterfaces(),
	m_pluginObjects(),
	m_pluginLoaders(),
	m_noDebugMessages(qEnvironmentVariableIsSet(Logger::logLevelEnvironmentVariable()))
{
	initPluginSearchPath();
}



PluginManager::~PluginManager()
{
	vDebug();

	for (auto pluginLoader : std::as_const(m_pluginLoaders))
	{
		pluginLoader->unload();
	}

	m_pluginInterfaces.clear();
	m_pluginObjects.clear();
}



void PluginManager::loadPlugins()
{
	loadPlugins(QStringLiteral("*") + VeyonCore::sharedLibrarySuffix());
}



void PluginManager::upgradePlugins()
{
	auto versions = VeyonCore::config().pluginVersions();

	// the platform plugins of Veyon < 4.12 (Linux, Windows) are part of veyon-core now
	versions.remove(QStringLiteral("{63928a8a-4c51-4bfd-888e-9e13c6f3907a}"));
	versions.remove(QStringLiteral("{1baa01e0-02d6-4494-a766-788f5b225991}"));

	for (auto pluginInterface : std::as_const(m_pluginInterfaces))
	{
		const auto pluginUid = pluginInterface->uid().toString();
		auto previousPluginVersion = QVersionNumber::fromString(versions.value(pluginUid).toString());
		if (previousPluginVersion.isNull())
		{
			previousPluginVersion = QVersionNumber(1, 1);
		}
		const auto currentPluginVersion = pluginInterface->version();
		if (currentPluginVersion > previousPluginVersion)
		{
			vDebug() << "Upgrading plugin" << pluginInterface->name()
					 << "from" << previousPluginVersion.toString()
					 << "to" << currentPluginVersion.toString();
			pluginInterface->upgrade(previousPluginVersion);
		}

		versions[pluginUid] = currentPluginVersion.toString();
	}

	VeyonCore::config().setPluginVersions(versions);
}



void PluginManager::registerExtraPluginInterface(QObject* pluginObject)
{
	auto pluginInterface = qobject_cast<PluginInterface*>(pluginObject);
	if (pluginInterface)
	{
		m_pluginInterfaces += pluginInterface;
		m_pluginObjects += pluginObject;

		// registered after the legacy secret migration (VeyonCore::initFeatures()), i.e. legacy
		// values of these rows are migrated at the next privileged start only
		Configuration::SecretPropertyRegistry::addPluginProperties(*pluginInterface);
	}
}



PluginUidList PluginManager::pluginUids() const
{
	PluginUidList pluginUidList;

	pluginUidList.reserve(m_pluginInterfaces.size());

	for (auto pluginInterface : std::as_const(m_pluginInterfaces))
	{
		pluginUidList += pluginInterface->uid();
	}

	return pluginUidList;
}



PluginInterface* PluginManager::pluginInterface(Plugin::Uid pluginUid)
{
	for (auto pluginInterface : std::as_const(m_pluginInterfaces))
	{
		if (pluginInterface->uid() == pluginUid)
		{
			return pluginInterface;
		}
	}

	return nullptr;
}



QString PluginManager::pluginName(Plugin::Uid pluginUid) const
{
	for (auto pluginInterface : m_pluginInterfaces)
	{
		if (pluginInterface->uid() == pluginUid)
		{
			return pluginInterface->name();
		}
	}

	return {};
}



QObject* PluginManager::loadPluginInstance(QPluginLoader& pluginLoader)
{
	// resolve all symbols at load time (RTLD_NOW on Linux), so that a plugin built against an
	// incompatible Veyon version fails to load instead of terminating the process with a symbol lookup
	// error as soon as a missing function is called
	pluginLoader.setLoadHints(pluginLoader.loadHints() | QLibrary::ResolveAllSymbolsHint);

	// load the library without instantiating the plugin, i.e. without running any of its code except
	// static initializers
	if (pluginLoader.load() == false)
	{
		// not reported for simple shared libraries
		if (pluginLoader.metaData().isEmpty() == false)
		{
			reportIncompatiblePlugin(pluginLoader.fileName(), pluginLoader.errorString());
		}
		return nullptr;
	}

	// there's no ABI compatibility between Veyon releases, so refuse plugins built for any other
	// Veyon version before their (potentially incompatible) vtables are used
	const auto pluginVersion = pluginBuildVersion(pluginLoader.fileName());
	if (pluginVersion != buildVersion())
	{
		const auto builtFor = pluginVersion.isEmpty() ? QStringLiteral("an unknown Veyon version") : QStringLiteral("Veyon %1").arg(pluginVersion);
		reportIncompatiblePlugin(pluginLoader.fileName(),
								 QStringLiteral("it was built for %1 but Veyon %2 requires plugins built for the "
												"same version")
									 .arg(builtFor, buildVersion()));
		pluginLoader.unload();
		return nullptr;
	}

	const auto pluginObject = pluginLoader.instance();
	if (pluginObject == nullptr)
	{
		reportIncompatiblePlugin(pluginLoader.fileName(), pluginLoader.errorString());
	}

	return pluginObject;
}



bool PluginManager::isLoadableInComponent(const QString& fileName, std::optional<VeyonCore::Component> component)
{
	// file name without directory and suffix, e.g. "pki-authority" for pki-authority.dll
	const auto baseName = fileName.section(QLatin1Char('/'), -1).section(QLatin1Char('\\'), -1).section(QLatin1Char('.'), 0, 0);
	if (baseName.compare(QLatin1String("pki-authority"), Qt::CaseInsensitive) == 0)
	{
		return component.has_value() &&
			(*component == VeyonCore::Component::CLI || *component == VeyonCore::Component::Configurator);
	}

	return true;
}



QString PluginManager::buildVersion()
{
	return QVersionNumber(VEYON_VERSION_MAJOR, VEYON_VERSION_MINOR, VEYON_VERSION_PATCH).toString();
}



QStringList PluginManager::incompatiblePluginFiles()
{
	QMutexLocker locker(&incompatiblePluginFilesMutex);
	return incompatiblePluginFilesList;
}



QString PluginManager::pluginBuildVersion(const QString& filePath)
{
	// resolve the symbol natively in the library loaded by QPluginLoader already, as a QLibrary for the
	// same file would share (and possibly unload) the plugin loader's library and plugin instance
	using BuildVersionFunction = const char* (*)();
	const auto symbol = "veyonPluginBuildVersion";

	QString version;

#if defined(Q_OS_WIN)
	const auto module = GetModuleHandleW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(filePath).utf16()));
	if (module)
	{
		const auto buildVersionFunction = reinterpret_cast<BuildVersionFunction>(GetProcAddress(module, symbol));
		if (buildVersionFunction)
		{
			version = QString::fromLatin1(buildVersionFunction());
		}
	}
#else
	const auto handle = dlopen(QFile::encodeName(filePath).constData(), RTLD_NOW | RTLD_NOLOAD);
	if (handle)
	{
		const auto buildVersionFunction = reinterpret_cast<BuildVersionFunction>(dlsym(handle, symbol));
		if (buildVersionFunction)
		{
			version = QString::fromLatin1(buildVersionFunction());
		}
		dlclose(handle);
	}
#endif

	return version;
}



void PluginManager::reportIncompatiblePlugin(const QString& filePath, const QString& reason)
{
	QMutexLocker locker(&incompatiblePluginFilesMutex);
	if (incompatiblePluginFilesList.contains(filePath) == false)
	{
		incompatiblePluginFilesList.append(filePath);
		locker.unlock();

		vCritical() << "plugin" << filePath << "is incompatible with this Veyon version and was not loaded:" << reason;
	}
}



void PluginManager::initPluginSearchPath()
{
	QDir dir(QCoreApplication::applicationDirPath());
	if (dir.cd(VeyonCore::pluginDir()))
	{
		const auto pluginSearchPath = dir.absolutePath();
		if (m_noDebugMessages == false)
		{
			vDebug() << "Adding plugin search path" << pluginSearchPath;
		}
		m_pluginSearchPaths.append(pluginSearchPath);
		QCoreApplication::addLibraryPath(pluginSearchPath);
	}
#if defined(VEYON_WITH_TESTS)
	// plugins of the build tree only for programs started from the build tree itself (an installed
	// test build must not pick them up a second time) and never in a process running as root (the
	// build tree is user-writable)
	const auto buildDir = QDir(QStringLiteral(CMAKE_BINARY_DIR)).canonicalPath();
	const auto applicationDir = QDir(QCoreApplication::applicationDirPath()).canonicalPath();
	if (buildDir.isEmpty() ||
		(applicationDir != buildDir && applicationDir.startsWith(buildDir + QLatin1Char('/')) == false))
	{
		return;
	}
#ifndef Q_OS_WIN
	if (geteuid() == 0)
	{
		return;
	}
#endif
	for (const auto& baseDir : {QStringLiteral(CMAKE_BINARY_DIR "/plugins/vncserver"),
								QStringLiteral(CMAKE_BINARY_DIR "/plugins/")})
	{
		const auto pluginDirs = QDir(baseDir).entryInfoList(QDir::AllDirs | QDir::NoDotAndDotDot);
		for (const auto& pluginDir : pluginDirs)
		{
			m_pluginSearchPaths.append(pluginDir.absoluteFilePath());
		}
	}
#endif
}



void PluginManager::loadPlugins(const QString& nameFilter)
{
	QFileInfoList plugins;
	for (const auto& pluginSearchPath : std::as_const(m_pluginSearchPaths))
	{
		plugins.append(QDir(pluginSearchPath).entryInfoList({nameFilter}));
	}

	for (const auto& fileInfo : plugins)
	{
		const auto fileName = fileInfo.fileName();

		// skip simple shared libraries
		if (fileName.startsWith(QLatin1String("lib")) &&
			fileName.startsWith(QLatin1String("libveyon")) == false)
		{
			continue;
		}

		// the platform plugins of Veyon < 4.12 are part of veyon-core now and must not be loaded a
		// second time if an update left them behind
		if (fileName.startsWith(QLatin1String("linux-platform.")) ||
			fileName.startsWith(QLatin1String("windows-platform.")))
		{
			if (m_noDebugMessages == false)
			{
				vDebug() << "ignoring obsolete platform plugin" << fileInfo.filePath();
			}
			continue;
		}

		const auto component = VeyonCore::instance() ? std::optional(VeyonCore::component()) : std::nullopt;
		if (isLoadableInComponent(fileName, component) == false)
		{
			if (m_noDebugMessages == false)
			{
				vDebug() << "not loading plugin" << fileInfo.filePath() << "in this component";
			}
			continue;
		}

		auto pluginLoader = new QPluginLoader(fileInfo.filePath(), this);
		auto pluginObject = loadPluginInstance(*pluginLoader);
		auto pluginInterface = qobject_cast<PluginInterface*>(pluginObject);

		// the same plugin a second time, e.g. a copy in another search path or a renamed leftover file
		const auto isDuplicate = pluginInterface &&
			std::any_of(m_pluginInterfaces.cbegin(), m_pluginInterfaces.cend(),
						[pluginInterface](const PluginInterface* loadedInterface) {
			return loadedInterface == pluginInterface ||
				loadedInterface->uid() == pluginInterface->uid();
		});
		if (isDuplicate && m_pluginInterfaces.contains(pluginInterface) == false)
		{
			vWarning() << "ignoring plugin" << pluginInterface->name() << "at" << fileInfo.filePath()
					   << "- a plugin with the same UID has been loaded already";
		}

		if (pluginObject && pluginInterface && isDuplicate == false)
		{
			if (m_noDebugMessages == false)
			{
				vDebug() << "discovered plugin" << pluginInterface->name() << "at" << fileInfo.filePath();
			}
			m_pluginInterfaces += pluginInterface; // clazy:exclude=reserve-candidates
			m_pluginObjects += pluginObject;	   // clazy:exclude=reserve-candidates
			m_pluginLoaders += pluginLoader;	   // clazy:exclude=reserve-candidates

			// before anything uses the registry, e.g. the legacy secret migration, which runs after
			// all plugins have been loaded (03-secretstore-config.md §3a)
			Configuration::SecretPropertyRegistry::addPluginProperties(*pluginInterface);
		}
		else
		{
			if (pluginObject && pluginInterface == nullptr)
			{
				vCritical() << "plugin" << fileInfo.filePath()
							<< "does not implement the plugin interface of this Veyon version and was not loaded";
			}
			// loadPluginInstance() calls QPluginLoader::load() explicitly, which takes an unload reference
			// even if the library has been loaded by another QPluginLoader already. Deleting a QPluginLoader does not
			// release this reference, so balance it here. Otherwise the plugin instance is not deleted in
			// ~PluginManager() but only by QtCore's library cleanup at process exit, i.e. after the
			// application object has been destroyed, which crashes in plugins owning GUI objects such as
			// a dummy QWindow.
			pluginLoader->unload();
			delete pluginLoader;
		}
	}
}
