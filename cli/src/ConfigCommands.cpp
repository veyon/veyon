// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

#include "CommandLineIO.h"
#include "ConfigCommands.h"
#include "Configuration/JsonStore.h"
#include "ConfigurationManager.h"
#include "CryptoCore.h"

#ifdef Q_OS_MACOS
#include <QCryptographicHash>
#include <QTemporaryFile>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// Reads the regular file with the given name completely and exactly once. The file belongs to an unprivileged
// user while the caller runs as root: a symbolic link as last path component is not followed, anything but a
// regular file (FIFO, device, directory) is refused without blocking, and so is an empty or oversized file.
static bool readRegularFile(const QString& fileName, QByteArray* data)
{
	static constexpr qsizetype MaximumSize = 16 * 1024 * 1024;
	static constexpr qsizetype ChunkSize = 64 * 1024;

	const auto fd = ::open(QFile::encodeName(fileName).constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
	{
		vCritical() << "could not open" << fileName << "-" << strerror(errno);
		return false;
	}

	struct stat st{};
	if (::fstat(fd, &st) != 0 || S_ISREG(st.st_mode) == false || st.st_size <= 0 || st.st_size > MaximumSize)
	{
		vCritical() << fileName << "is not a regular file with a size between 1 and" << MaximumSize << "bytes";
		::close(fd);
		return false;
	}

	data->clear();

	QByteArray chunk(ChunkSize, Qt::Uninitialized);
	while (true)
	{
		const auto bytesRead = ::read(fd, chunk.data(), size_t(chunk.size()));
		if (bytesRead == 0)
		{
			break;
		}
		if (bytesRead < 0 && errno == EINTR)
		{
			continue;
		}
		// the file can grow after fstat()
		if (bytesRead < 0 || data->size() + qsizetype(bytesRead) > MaximumSize)
		{
			vCritical() << "could not read" << fileName << "or it is too large";
			::close(fd);
			data->clear();
			return false;
		}
		data->append(chunk.constData(), qsizetype(bytesRead));
	}

	::close(fd);

	return true;
}
#endif


ConfigCommands::ConfigCommands(QObject* parent) :
	QObject(parent),
	m_commands({
		{QStringLiteral("clear"), tr("Clear system-wide Veyon configuration")},
		{QStringLiteral("list"), tr("List all configuration keys and values")},
		{QStringLiteral("import"), tr("Import configuration from given file")},
		{QStringLiteral("export"), tr("Export configuration to given file")},
		{QStringLiteral("get"), tr("Read and output configuration value for given key")},
		{QStringLiteral("set"), tr("Write given value to given configuration key")},
		{QStringLiteral("unset"), tr("Unset (remove) given configuration key")},
		{QStringLiteral("upgrade"), tr("Upgrade and save configuration of program and plugins")},
	})
{
}



QStringList ConfigCommands::commands() const
{
	return m_commands.keys();
}



QString ConfigCommands::commandHelp(const QString& command) const
{
	return m_commands.value(command);
}



CommandLinePluginInterface::RunResult ConfigCommands::handle_clear(const QStringList& arguments)
{
	Q_UNUSED(arguments);

	if (ConfigurationManager().clearConfiguration())
	{
		return Successful;
	}

	return Failed;
}



CommandLinePluginInterface::RunResult ConfigCommands::handle_list(const QStringList& arguments)
{
	auto listMode = ListMode::Values;

	if (arguments.value(0) == QLatin1String("defaults"))
	{
		listMode = ListMode::Defaults;
	}
	else if (arguments.value(0) == QLatin1String("types"))
	{
		listMode = ListMode::Types;
	}

	listConfiguration(listMode);

	return NoResult;
}



CommandLinePluginInterface::RunResult ConfigCommands::handle_import(const QStringList& arguments)
{
	QString fileName = arguments.value(0);

	if (fileName.isEmpty() || QFile(fileName).exists() == false)
	{
		return operationError(tr("Please specify an existing configuration file to import."));
	}

	if (QFileInfo(fileName).isReadable() == false)
	{
		return operationError(tr("Configuration file is not readable!"));
	}

	Configuration::JsonStore xs(Configuration::Store::Scope::System, fileName);

#ifdef Q_OS_MACOS
	// Veyon Configurator saves the system-wide configuration through this command on macOS, so settings it
	// removed must not survive
	if (arguments.value(1) == QLatin1String("--replace"))
	{
		// The file is in the temporary directory of the unprivileged user while this command runs as root, so
		// it can be replaced or truncated at any time: read it exactly once and only accept the content the
		// Configurator has written (it passes the SHA-256 hash of it, which is part of the command the
		// administrator agrees to).
		const auto expectedHash = arguments.value(2).toLatin1().toLower();
		QByteArray configurationData;
		if (expectedHash.isEmpty())
		{
			vCritical() << "--replace requires the SHA-256 hash of the configuration file as next argument";
			return operationError(tr("Configuration file is not readable!"));
		}
		if (readRegularFile(fileName, &configurationData) == false)
		{
			return operationError(tr("Configuration file is not readable!"));
		}
		if (QCryptographicHash::hash(configurationData, QCryptographicHash::Sha256).toHex() != expectedHash)
		{
			vCritical() << "the content of" << fileName << "does not have the expected SHA-256 hash";
			return operationError(tr("Configuration file is not readable!"));
		}

		// Import the verified bytes, not the file of the user again: JsonStore reads from a path, so give it a
		// private copy. The copy is only ever accessed through the open descriptor (/dev/fd/<n> refers to the
		// descriptor itself and shares its file position), so it does not matter where the temporary file is
		// and whether somebody can replace its directory entry.
		QTemporaryFile verifiedFile;
		if (verifiedFile.open() == false ||
			verifiedFile.write(configurationData) != configurationData.size() ||
			verifiedFile.flush() == false ||
			verifiedFile.seek(0) == false ||
			::lseek(verifiedFile.handle(), 0, SEEK_SET) != 0)
		{
			vCritical() << "could not create a private copy of" << fileName;
			return operationError(tr("Configuration file is not readable!"));
		}

		Configuration::JsonStore verifiedStore(Configuration::Store::Scope::System,
											   QStringLiteral("/dev/fd/%1").arg(verifiedFile.handle()));

		// Never replace the configuration by nothing (JsonStore yields an empty object for an unreadable,
		// truncated or invalid file).
		const VeyonConfiguration loadedConfiguration(&verifiedStore);
		if (loadedConfiguration.data().isEmpty())
		{
			return operationError(tr("Configuration file is not readable!"));
		}

		VeyonCore::config().clear();
		VeyonCore::config() += loadedConfiguration;

		return applyConfiguration();
	}
#endif

	// merge configuration
	VeyonCore::config() += VeyonConfiguration(&xs);

	return applyConfiguration();
}



CommandLinePluginInterface::RunResult ConfigCommands::handle_export(const QStringList& arguments)
{
	QString fileName = arguments.value(0);

	if (fileName.isEmpty())
	{
		return operationError(tr("Please specify a valid filename for the configuration export."));
	}

	QFileInfo fileInfo(fileName);
	if (fileInfo.exists() && fileInfo.isWritable() == false)
	{
		return operationError(tr("Output file is not writable!"));
	}

	if (fileInfo.exists() == false && QFileInfo(fileInfo.dir().path()).isWritable() == false)
	{
		return operationError(tr("Output directory is not writable!"));
	}

	// write current configuration to output file
	Configuration::JsonStore(Configuration::Store::Scope::System, fileName).flush(&VeyonCore::config());

	return Successful;
}



CommandLinePluginInterface::RunResult ConfigCommands::handle_get(const QStringList& arguments)
{
	QString key = arguments.value(0);

	if (key.isEmpty())
	{
		return operationError(tr("Please specify a valid key."));
	}

	QStringList keyParts = key.split(QLatin1Char('/'));
	key = keyParts.last();
	QString parentKey;

	if (keyParts.size() > 1)
	{
		parentKey = keyParts.mid(0, keyParts.size() - 1).join(QLatin1Char('/'));
	}

	if (VeyonCore::config().hasValue(key, parentKey) == false)
	{
		return operationError(tr("Specified key does not exist in current configuration!"));
	}

	CommandLineIO::print(printableConfigurationValue(VeyonCore::config().value(key, parentKey, QVariant())));

	return NoResult;
}



CommandLinePluginInterface::RunResult ConfigCommands::handle_set(const QStringList& arguments)
{
	auto key = arguments.value(0);
	auto value = arguments.value(1);
	auto type = arguments.value(2);

	if (key.isEmpty())
	{
		return operationError(tr("Please specify a valid key."));
	}

	if (value.isEmpty())
	{
		return operationError(tr("Please specify a valid value."));
	}

	const auto keyParts = key.split(QLatin1Char('/'));
	key = keyParts.last();
	QString parentKey;

	if (keyParts.size() > 1)
	{
		parentKey = keyParts.mid(0, keyParts.size() - 1).join(QLatin1Char('/'));
	}

	auto valueType = QMetaType::UnknownType;
	const auto property = Configuration::Property::find(&VeyonCore::config(), key, parentKey);

	if (property)
	{
		valueType = static_cast<QMetaType::Type>(property->variantValue().userType());
	}

	QVariant configValue = value;

	if (type == QLatin1String("json") ||
		valueType == QMetaType::QJsonArray)
	{
		configValue = QJsonDocument::fromJson(value.toUtf8()).array();
	}
	else if (key.contains(QStringLiteral("password"), Qt::CaseInsensitive) ||
			 type == QLatin1String("password"))
	{
		configValue = VeyonCore::cryptoCore().encryptPassword(value.toUtf8());
	}
	else if (type == QLatin1String("list") ||
			 valueType == QMetaType::QStringList)
	{
		configValue = value.split(QLatin1Char(';'));
	}

	VeyonCore::config().setValue(key, configValue, parentKey);

	return applyConfiguration();
}



CommandLinePluginInterface::RunResult ConfigCommands::handle_unset(const QStringList& arguments)
{
	QString key = arguments.value(0);

	if (key.isEmpty())
	{
		return operationError(tr("Please specify a valid key."));
	}

	QStringList keyParts = key.split(QLatin1Char('/'));
	key = keyParts.last();
	QString parentKey;

	if (keyParts.size() > 1)
	{
		parentKey = keyParts.mid(0, keyParts.size() - 1).join(QLatin1Char('/'));
	}

	VeyonCore::config().removeValue(key, parentKey);

	return applyConfiguration();
}



CommandLinePluginInterface::RunResult ConfigCommands::handle_upgrade(const QStringList& arguments)
{
	Q_UNUSED(arguments);

	// upgrade already happened while loading plugins so only save upgraded configuration
	return applyConfiguration();
}



void ConfigCommands::listConfiguration(ListMode listMode) const
{
	QTextStream stdoutStream(stdout);

	const auto properties = VeyonCore::config().findChildren<Configuration::Property*>();

	for (auto property : properties)
	{
		if (property->flags().testFlag(Configuration::Property::Flag::Legacy))
		{
			continue;
		}

		stdoutStream << property->absoluteKey() << "=";
		switch (listMode)
		{
		case ListMode::Values:
			stdoutStream << printableConfigurationValue(property->variantValue());
			break;
		case ListMode::Defaults:
			stdoutStream << printableConfigurationValue(property->defaultValue());
			break;
		case ListMode::Types:
			stdoutStream << QStringLiteral("[%1]").arg(QString::fromLatin1(
														   property->defaultValue().typeName())
														   .replace(QLatin1Char('Q'), QString())
														   .toLower());
			break;
		}
		stdoutStream << Qt::endl;
	}
}



CommandLinePluginInterface::RunResult ConfigCommands::applyConfiguration()
{
	ConfigurationManager configurationManager;

	if (configurationManager.saveConfiguration() == false ||
		configurationManager.applyConfiguration() == false)
	{
		return operationError(configurationManager.errorString());
	}

	return Successful;
}



QString ConfigCommands::printableConfigurationValue(const QVariant& value)
{
	if (value.userType() == QMetaType::QString ||
		value.userType() == QMetaType::QUuid ||
		value.userType() == QMetaType::UInt ||
		value.userType() == QMetaType::Int ||
		value.userType() == QMetaType::Bool)
	{
		return value.toString();
	}

	if (value.userType() == QMetaType::QStringList)
	{
		return value.toStringList().join(QLatin1Char(';'));
	}

	if (value.userType() == QMetaType::QJsonArray)
	{
		return QString::fromUtf8(QJsonDocument(value.toJsonArray()).toJson(QJsonDocument::Compact));
	}

	if (value.userType() == QMetaType::QJsonObject)
	{
		return QString::fromUtf8(QJsonDocument(value.toJsonObject()).toJson(QJsonDocument::Compact));
	}

	if (QMetaType(value.userType()).flags().testFlag(QMetaType::IsEnumeration))
	{
		return QString::number(value.toInt());
	}

	return {};
}



CommandLinePluginInterface::RunResult ConfigCommands::operationError(const QString& message)
{
	CommandLineIO::error(message);

	return Failed;
}
