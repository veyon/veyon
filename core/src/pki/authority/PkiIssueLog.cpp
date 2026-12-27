// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include "PkiIssueLog.h"

#include <algorithm>
#include <cmath>

namespace PkiIssueLogKeys {
inline constexpr auto Version = QLatin1String("v");
inline constexpr auto Entries = QLatin1String("entries");
inline constexpr auto Sequence = QLatin1String("sequence");
inline constexpr auto Serial = QLatin1String("serial");
inline constexpr auto Issuer = QLatin1String("issuer");
inline constexpr auto CommonName = QLatin1String("commonName");
inline constexpr auto DnsNames = QLatin1String("dnsNames");
inline constexpr auto IpAddresses = QLatin1String("ipAddresses");
inline constexpr auto Spki = QLatin1String("spki");
inline constexpr auto NotBefore = QLatin1String("notBefore");
inline constexpr auto NotAfter = QLatin1String("notAfter");
inline constexpr auto IssuedAt = QLatin1String("issuedAt");
inline constexpr auto State = QLatin1String("state");
inline constexpr auto StateChangedAt = QLatin1String("stateChangedAt");
inline constexpr auto Approver = QLatin1String("approver");
inline constexpr auto NameSource = QLatin1String("nameSource");
inline constexpr auto SourceAddress = QLatin1String("sourceAddress");
}

// 9999-12-31T23:59:59Z
static constexpr qint64 MaximumLogTime = 253402300799LL;
static constexpr int EntryMemberCount = 15;
static constexpr int MaximumSerialHexDigits = 40;
static constexpr int MaximumCommonNameLength = 64;



bool PkiIssueLogEntry::sharesNameWith(const QStringList& otherDnsNames, const QStringList& otherIpAddresses) const
{
	for (const auto& name : otherDnsNames)
	{
		if (dnsNames.contains(name))
		{
			return true;
		}
	}

	for (const auto& address : otherIpAddresses)
	{
		if (ipAddresses.contains(address))
		{
			return true;
		}
	}

	return false;
}



QString PkiIssueLogEntry::stateName(State state)
{
	switch (state)
	{
	case State::Issued: return QStringLiteral("issued");
	case State::Superseded: return QStringLiteral("superseded");
	case State::Revoked: return QStringLiteral("revoked");
	}

	return {};
}



QString PkiIssueLogEntry::nameSourceName(NameSource nameSource)
{
	switch (nameSource)
	{
	case NameSource::Directory: return QStringLiteral("directory");
	case NameSource::Dns: return QStringLiteral("dns");
	case NameSource::MulticastDns: return QStringLiteral("mdns");
	case NameSource::ReverseDns: return QStringLiteral("ptr");
	case NameSource::Admin: return QStringLiteral("admin");
	case NameSource::Local: return QStringLiteral("local");
	}

	return {};
}



static std::optional<qint64> integerValue(const QJsonValue& value, qint64 minimum, qint64 maximum)
{
	if (value.isDouble() == false)
	{
		return {};
	}

	const auto number = value.toDouble();
	if (std::isfinite(number) == false || std::floor(number) != number ||
		number < double(minimum) || number > double(maximum))
	{
		return {};
	}

	return qint64(number);
}



static bool isLowerCaseHex(const QString& text, int minimumLength, int maximumLength)
{
	if (text.size() < minimumLength || text.size() > maximumLength)
	{
		return false;
	}

	for (const auto character : text)
	{
		if ((character < u'0' || character > u'9') && (character < u'a' || character > u'f'))
		{
			return false;
		}
	}

	return true;
}



// printable text without control, format or separator characters other than space
static bool isDisplaySafeText(const QString& text, int maximumLength)
{
	if (text.size() > maximumLength)
	{
		return false;
	}

	for (const auto character : text)
	{
		const auto category = character.category();
		if (character.isNull() || category == QChar::Other_Control || category == QChar::Other_Format ||
			category == QChar::Other_Surrogate || category == QChar::Other_NotAssigned ||
			category == QChar::Separator_Line || category == QChar::Separator_Paragraph)
		{
			return false;
		}
	}

	return true;
}



template<typename Enum>
static std::optional<Enum> enumValue(const QJsonValue& value, QString (*name)(Enum), std::initializer_list<Enum> values)
{
	// one return of a named std::optional: GCC 8 warns about "may be used uninitialized" otherwise
	std::optional<Enum> result;
	if (value.isString())
	{
		for (const auto candidate : values)
		{
			if (value.toString() == name(candidate))
			{
				result = candidate;
				break;
			}
		}
	}

	return result;
}



static std::optional<QStringList> nameList(const QJsonValue& value, QString (*normalize)(const QString&))
{
	if (value.isArray() == false || value.toArray().size() > PkiIssueLog::MaximumNamesPerEntry)
	{
		return {};
	}

	QStringList names;
	const auto array = value.toArray();
	for (const auto& item : array)
	{
		// stored in normalised form only
		if (item.isString() == false || normalize(item.toString()) != item.toString() ||
			names.contains(item.toString()))
		{
			return {};
		}
		names.append(item.toString());
	}

	return names;
}



static std::optional<PkiIssueLogEntry> parseEntry(const QJsonValue& value)
{
	using namespace PkiIssueLogKeys;
	using State = PkiIssueLogEntry::State;
	using NameSource = PkiIssueLogEntry::NameSource;

	if (value.isObject() == false || value.toObject().size() != EntryMemberCount)
	{
		return {};
	}

	const auto object = value.toObject();

	PkiIssueLogEntry entry;

	const auto sequence = integerValue(object.value(Sequence), 1, qint64(1) << 52);
	const auto notBefore = integerValue(object.value(NotBefore), 0, MaximumLogTime);
	const auto notAfter = integerValue(object.value(NotAfter), 0, MaximumLogTime);
	const auto issuedAt = integerValue(object.value(IssuedAt), 0, MaximumLogTime);
	const auto stateChangedAt = integerValue(object.value(StateChangedAt), 0, MaximumLogTime);
	const auto state = enumValue<State>(object.value(PkiIssueLogKeys::State), &PkiIssueLogEntry::stateName,
										{State::Issued, State::Superseded, State::Revoked});
	const auto nameSource = enumValue<NameSource>(object.value(PkiIssueLogKeys::NameSource), &PkiIssueLogEntry::nameSourceName,
												  {NameSource::Directory, NameSource::Dns, NameSource::MulticastDns,
												   NameSource::ReverseDns, NameSource::Admin, NameSource::Local});
	const auto dnsNames = nameList(object.value(DnsNames), &PkiIssueLog::normalizedDnsName);
	const auto ipAddresses = nameList(object.value(IpAddresses), &PkiIssueLog::normalizedIpAddress);

	if (sequence.has_value() == false || notBefore.has_value() == false || notAfter.has_value() == false ||
		issuedAt.has_value() == false || stateChangedAt.has_value() == false || *notBefore > *notAfter ||
		state.has_value() == false || nameSource.has_value() == false ||
		dnsNames.has_value() == false || ipAddresses.has_value() == false ||
		(dnsNames->isEmpty() && ipAddresses->isEmpty()) ||
		dnsNames->size() + ipAddresses->size() > PkiIssueLog::MaximumNamesPerEntry)
	{
		return {};
	}

	const auto serial = object.value(Serial).toString();
	const auto issuer = object.value(Issuer).toString();
	const auto spki = object.value(Spki).toString();
	const auto commonName = object.value(CommonName).toString();
	const auto approver = object.value(Approver).toString();
	const auto sourceAddress = object.value(SourceAddress).toString();

	if (object.value(Serial).isString() == false || PkiIssueLog::normalizedSerial(serial) != serial ||
		object.value(Issuer).isString() == false || isLowerCaseHex(issuer, 64, 64) == false ||
		object.value(Spki).isString() == false || isLowerCaseHex(spki, 64, 64) == false ||
		object.value(CommonName).isString() == false || commonName.isEmpty() ||
		isDisplaySafeText(commonName, MaximumCommonNameLength) == false ||
		object.value(Approver).isString() == false || approver.isEmpty() ||
		isDisplaySafeText(approver, PkiIssueLog::MaximumApproverLength) == false ||
		object.value(SourceAddress).isString() == false ||
		(sourceAddress.isEmpty() == false && PkiIssueLog::normalizedIpAddress(sourceAddress) != sourceAddress))
	{
		return {};
	}

	entry.sequence = *sequence;
	entry.serial = serial;
	entry.issuer = issuer;
	entry.commonName = commonName;
	entry.dnsNames = *dnsNames;
	entry.ipAddresses = *ipAddresses;
	entry.spki = spki;
	entry.notBefore = *notBefore;
	entry.notAfter = *notAfter;
	entry.issuedAt = *issuedAt;
	entry.state = *state;
	entry.stateChangedAt = *stateChangedAt;
	entry.approver = approver;
	entry.nameSource = *nameSource;
	entry.sourceAddress = sourceAddress;

	return entry;
}



std::optional<PkiIssueLog> PkiIssueLog::parse(Veyon::Crypto::ByteView json)
{
	if (json.size() > MaximumEncodedSize)
	{
		return {};
	}

	QJsonParseError parseError{};
	const auto document = QJsonDocument::fromJson(QByteArray::fromRawData(json.data(), json.size()), &parseError);
	if (parseError.error != QJsonParseError::NoError || document.isObject() == false)
	{
		return {};
	}

	const auto root = document.object();
	const auto entries = root.value(PkiIssueLogKeys::Entries);
	if (root.size() != 2 ||
		integerValue(root.value(PkiIssueLogKeys::Version), Version, Version).has_value() == false ||
		entries.isArray() == false || entries.toArray().size() > MaximumEntries)
	{
		return {};
	}

	PkiIssueLog log;
	QSet<QString> serials;
	qint64 previousSequence = 0;

	const auto array = entries.toArray();
	for (const auto& value : array)
	{
		auto entry = parseEntry(value);
		if (entry.has_value() == false || entry->sequence <= previousSequence || serials.contains(entry->serial))
		{
			return {};
		}
		previousSequence = entry->sequence;
		serials.insert(entry->serial);
		log.m_entries.append(std::move(*entry));
	}

	return log;
}



QByteArray PkiIssueLog::toJson() const
{
	using namespace PkiIssueLogKeys;

	QJsonArray entries;
	for (const auto& entry : m_entries)
	{
		entries.append(QJsonObject{
			{Sequence, entry.sequence},
			{Serial, entry.serial},
			{Issuer, entry.issuer},
			{CommonName, entry.commonName},
			{DnsNames, QJsonArray::fromStringList(entry.dnsNames)},
			{IpAddresses, QJsonArray::fromStringList(entry.ipAddresses)},
			{Spki, entry.spki},
			{NotBefore, entry.notBefore},
			{NotAfter, entry.notAfter},
			{IssuedAt, entry.issuedAt},
			{PkiIssueLogKeys::State, PkiIssueLogEntry::stateName(entry.state)},
			{StateChangedAt, entry.stateChangedAt},
			{Approver, entry.approver},
			{PkiIssueLogKeys::NameSource, PkiIssueLogEntry::nameSourceName(entry.nameSource)},
			{SourceAddress, entry.sourceAddress},
		});
	}

	return QJsonDocument(QJsonObject{{PkiIssueLogKeys::Version, Version}, {Entries, entries}}).toJson(QJsonDocument::Compact);
}



const PkiIssueLogEntry* PkiIssueLog::entry(const QString& serial) const
{
	const auto normalized = normalizedSerial(serial);
	for (const auto& entry : m_entries)
	{
		if (normalized.isEmpty() == false && entry.serial == normalized)
		{
			return &entry;
		}
	}

	return nullptr;
}



PkiIssueLogEntry* PkiIssueLog::entry(const QString& serial)
{
	return const_cast<PkiIssueLogEntry*>(std::as_const(*this).entry(serial));
}



const PkiIssueLogEntry* PkiIssueLog::latestEntryForNames(const QStringList& dnsNames, const QStringList& ipAddresses) const
{
	const PkiIssueLogEntry* latest = nullptr;
	for (const auto& entry : m_entries)
	{
		// entries are sorted by sequence
		if (entry.sharesNameWith(dnsNames, ipAddresses))
		{
			latest = &entry;
		}
	}

	return latest;
}



QList<PkiIssueLogEntry*> PkiIssueLog::entriesForNames(const QStringList& dnsNames, const QStringList& ipAddresses)
{
	QList<PkiIssueLogEntry*> entries;
	for (auto& entry : m_entries)
	{
		if (entry.sharesNameWith(dnsNames, ipAddresses))
		{
			entries.append(&entry);
		}
	}

	return entries;
}



qint64 PkiIssueLog::newestIssueTime() const
{
	qint64 newest = 0;
	for (const auto& entry : m_entries)
	{
		newest = qMax(newest, entry.issuedAt);
	}

	return newest;
}



int PkiIssueLog::usagePercent() const
{
	const auto entriesPercent = qint64(m_entries.size()) * 100 / MaximumEntries;
	const auto sizePercent = qint64(toJson().size()) * 100 / MaximumEncodedSize;
	return int(std::clamp<qint64>(std::max(entriesPercent, sizePercent), 0, 100));
}



bool PkiIssueLog::append(PkiIssueLogEntry newEntry)
{
	if (m_entries.size() >= MaximumEntries || entry(newEntry.serial) != nullptr)
	{
		return false;
	}

	newEntry.sequence = m_entries.isEmpty() ? 1 : m_entries.constLast().sequence + 1;
	m_entries.append(std::move(newEntry));

	return true;
}



int PkiIssueLog::applyRetention(qint64 now)
{
	const auto previousSize = m_entries.size();

	m_entries.erase(std::remove_if(m_entries.begin(), m_entries.end(), [now](const PkiIssueLogEntry& entry) {
		// expired "issued" entries as well: they no longer block a name (no unbounded growth)
		return entry.notAfter + RetentionSeconds < now;
	}),
					m_entries.end());

	return int(previousSize - m_entries.size());
}



QList<PkiIssueLogEntry> PkiIssueLog::removeSupersededEntries(const QStringList& dnsNames, const QStringList& ipAddresses)
{
	QList<PkiIssueLogEntry> removed;
	m_entries.erase(std::remove_if(m_entries.begin(), m_entries.end(), [&](const PkiIssueLogEntry& entry) {
		if (entry.state == PkiIssueLogEntry::State::Superseded && entry.sharesNameWith(dnsNames, ipAddresses))
		{
			removed.append(entry);
			return true;
		}
		return false;
	}),
					m_entries.end());

	return removed;
}



QString PkiIssueLog::normalizedSerial(const QString& serial)
{
	if (isLowerCaseHex(serial.toLower(), 1, MaximumSerialHexDigits) == false)
	{
		return {};
	}

	auto normalized = serial.toLower();
	while (normalized.size() > 1 && normalized.startsWith(QLatin1Char('0')))
	{
		normalized.remove(0, 1);
	}

	// zero is not a valid serial number (RFC 5280 §4.1.2.2)
	return normalized == QLatin1String("0") ? QString{} : normalized;
}



QString PkiIssueLog::normalizedDnsName(const QString& name)
{
	static const QRegularExpression labelPattern(
		QRegularExpression::anchoredPattern(QStringLiteral("[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?")));

	auto normalized = name.toLower();
	if (normalized.endsWith(QLatin1Char('.')))
	{
		normalized.chop(1);
	}

	if (normalized.isEmpty() || normalized.size() > 253 || QHostAddress(normalized).isNull() == false)
	{
		return {};
	}

	const auto labels = normalized.split(QLatin1Char('.'));
	for (const auto& label : labels)
	{
		if (labelPattern.match(label).hasMatch() == false)
		{
			return {};
		}
	}

	return normalized;
}



QString PkiIssueLog::normalizedIpAddress(const QString& address)
{
	const QHostAddress hostAddress(address);
	if (hostAddress.isNull() || hostAddress.scopeId().isEmpty() == false ||
		(hostAddress.protocol() != QAbstractSocket::IPv4Protocol && hostAddress.protocol() != QAbstractSocket::IPv6Protocol))
	{
		return {};
	}

	return hostAddress.toString();
}
