// SPDX-FileCopyrightText: 2009-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSettings>

#include "Configuration/LocalStore.h"
#include "Configuration/Object.h"

#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
#endif


namespace Configuration {

LocalStore::LocalStore(Scope scope) :
	Store(Store::Backend::Local, scope)
{
}



static void loadSettingsTree(Object* obj, QSettings* s,
							 const QString& parentKey)
{
	const auto childGroups = s->childGroups();

	for (const auto& g : childGroups)
	{
		const QString subParentKey = parentKey +
			(parentKey.isEmpty() ? QString() : QStringLiteral("/")) + g;
		s->beginGroup(g);
		loadSettingsTree(obj, s, subParentKey);
		s->endGroup();
	}

	const auto childKeys = s->childKeys();

	for (const auto& k : childKeys)
	{
		const auto stringValue = s->value(k).toString();
		static const QRegularExpression jsonValueRX(QStringLiteral("^@JsonValue(\\(.*\\))$"));
		const auto jsonValueMatch = jsonValueRX.match(stringValue);

		if (jsonValueMatch.hasMatch())
		{
			auto jsonValue = QJsonDocument::fromJson(QByteArray::fromBase64(jsonValueMatch.captured(1).toUtf8())).object();
			if (jsonValue.contains(QStringLiteral("a")))
			{
				obj->setValue(k, jsonValue[QStringLiteral("a")].toArray(), parentKey);
			}
			else if (jsonValue.contains(QStringLiteral("o")))
			{
				obj->setValue(k, jsonValue[QStringLiteral("o")].toObject(), parentKey);
			}
			else
			{
				vCritical() << "trying to load unknown JSON value type!";
			}
		}
		else
		{
			obj->setValue(k, s->value(k), parentKey);
		}
	}
}



void LocalStore::load(Object* obj)
{
	auto s = createSettingsObject();
	loadSettingsTree(obj, s, {});
	delete s;
}



static QString serializeJsonValue(const QJsonValue& jsonValue)
{
	QJsonObject jsonObject;

	if (jsonValue.isArray())
	{
		jsonObject[QStringLiteral("a")] = jsonValue;
	}
	else if (jsonValue.isObject())
	{
		jsonObject[QStringLiteral("o")] = jsonValue;
	}
	else
	{
		vCritical() << "trying to save unknown JSON value type" << jsonValue.type();
	}

	return QStringLiteral("@JsonValue(%1)").arg(QString::fromLatin1(QJsonDocument(jsonObject).toJson(QJsonDocument::Compact).toBase64()));
}



static void saveSettingsTree(const Object::DataMap& dataMap, QSettings* s)
{
	for (auto it = dataMap.begin(); it != dataMap.end(); ++it)
	{
		if (it.value().userType() == QMetaType::QVariantMap)
		{
			s->beginGroup(it.key());
			saveSettingsTree(it.value().toMap(), s);
			s->endGroup();
		}
		else if (it.value().userType() == QMetaType::QJsonArray)
		{
			s->setValue(it.key(), serializeJsonValue(it.value().toJsonArray()));
		}
		else if (it.value().userType() == QMetaType::QJsonObject)
		{
			s->setValue(it.key(), serializeJsonValue(it.value().toJsonObject()));
		}
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
		else if (it.value().metaType().flags().testFlag(QMetaType::IsEnumeration))
#else
		else if (QMetaType(it.value().userType()).flags().testFlag(QMetaType::IsEnumeration))
#endif
		{
			s->setValue(it.key(), it.value().toInt());
		}
		else
		{
			s->setValue(it.key(), it.value());
		}
	}
}



// the keys saveSettingsTree() writes
static void collectSettingsKeys(const Object::DataMap& dataMap, const QString& parentKey, QStringList& keys)
{
	for (auto it = dataMap.begin(); it != dataMap.end(); ++it)
	{
		const auto key = parentKey.isEmpty() ? it.key() : parentKey + QLatin1Char('/') + it.key();
		if (it.value().userType() == QMetaType::QVariantMap)
		{
			collectSettingsKeys(it.value().toMap(), key, keys);
		}
		else
		{
			keys.append(key);
		}
	}
}



#ifdef Q_OS_WIN
// deletes the value of the key without touching the registry key of the same path (a group); the
// location is the one of createSettingsObject()
static void removeRegistryValue(Store::Scope scope, const QString& key)
{
	const auto separator = key.lastIndexOf(QLatin1Char('/'));
	auto path = QStringLiteral("Software\\%1\\%2").arg(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	if (separator > 0)
	{
		path += QLatin1Char('\\') + key.left(separator).replace(QLatin1Char('/'), QLatin1Char('\\'));
	}
	const auto valueName = key.mid(separator + 1);

	HKEY handle = nullptr;
	auto result = RegOpenKeyExW(scope == Store::Scope::System ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER,
								reinterpret_cast<const wchar_t*>(path.utf16()), 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &handle);
	if (result == ERROR_SUCCESS)
	{
		result = RegDeleteValueW(handle, reinterpret_cast<const wchar_t*>(valueName.utf16()));
		RegCloseKey(handle);
	}
	if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND)
	{
		vWarning() << "could not remove the obsolete configuration value" << key << "- error" << result;
	}
}
#endif



void LocalStore::flush(const Object* obj)
{
	auto s = createSettingsObject();
	s->setFallbacksEnabled(false);

	// The values are written in place and the obsolete ones removed afterwards, instead of clearing
	// everything first: the Windows registry is changed immediately, so a process starting meanwhile
	// would read an empty or partial configuration (e.g. without access control rules) and keep it.
	const auto previousKeys = s->allKeys();
	QStringList savedKeys;
	collectSettingsKeys(obj->data(), {}, savedKeys);
#ifdef Q_OS_WIN
	// registry keys and value names are case-insensitive
	static constexpr auto KeyCaseSensitivity = Qt::CaseInsensitive;
#else
	static constexpr auto KeyCaseSensitivity = Qt::CaseSensitive;
#endif
	const auto isObsolete = [&savedKeys](const QString& key) { return savedKeys.contains(key, KeyCaseSensitivity) == false; };
	const auto isGroupNow = [&savedKeys](const QString& key) {
		const auto prefix = key + QLatin1Char('/');
		return std::any_of(savedKeys.cbegin(), savedKeys.cend(),
						   [&prefix](const QString& savedKey) { return savedKey.startsWith(prefix, KeyCaseSensitivity); });
	};

	// An obsolete value whose name is a group now would replace the group at the next load.
	// QSettings::remove() also removes everything below the key, so it goes before the group is
	// written. In the registry, which is changed at once, a group that exists next to the value
	// already must not be missing even for a moment: only the value is deleted there.
	for (const auto& previousKey : previousKeys)
	{
		if (isObsolete(previousKey) && isGroupNow(previousKey))
		{
#ifdef Q_OS_WIN
			removeRegistryValue(scope(), previousKey);
#else
			s->remove(previousKey);
#endif
		}
	}

	saveSettingsTree(obj->data(), s);

	for (const auto& previousKey : previousKeys)
	{
		if (isObsolete(previousKey) && isGroupNow(previousKey) == false)
		{
			s->remove(previousKey);
		}
	}

	delete s;
}



bool LocalStore::isWritable() const
{
	auto s = createSettingsObject();
	bool ret = s->isWritable();
	delete s;

	return ret;
}



void LocalStore::clear()
{
	auto s = createSettingsObject();
	s->setFallbacksEnabled(false);
	s->clear();
	delete s;
}



QSettings* LocalStore::createSettingsObject() const
{
	return new QSettings(
#ifdef Q_OS_WIN
		QSettings::Registry64Format,
#else
		QSettings::NativeFormat,
#endif
		scope() == Scope::System ? QSettings::SystemScope : QSettings::UserScope,
		QCoreApplication::organizationName(),
		QCoreApplication::applicationName());
}


}
