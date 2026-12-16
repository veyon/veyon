// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include "Hash.h"
#include "Hmac.h"
#include "PkiRequestStore.h"
#include "Random.h"
#include "pki/PkiEnrollmentProtocol.h"

#include <algorithm>
#include <cmath>

// named instead of anonymous: unique within unity builds
namespace PkiRequestStorePrivate {

namespace Keys {
inline constexpr auto Version = QLatin1String("v");
inline constexpr auto NextNumber = QLatin1String("nextNumber");
inline constexpr auto IdKey = QLatin1String("idKey");
inline constexpr auto Requests = QLatin1String("requests");
inline constexpr auto PreApprovals = QLatin1String("preApprovals");
inline constexpr auto Renewals = QLatin1String("renewals");
inline constexpr auto Number = QLatin1String("number");
inline constexpr auto IdHash = QLatin1String("idHash");
inline constexpr auto State = QLatin1String("state");
inline constexpr auto Kind = QLatin1String("kind");
inline constexpr auto Hostname = QLatin1String("hostname");
inline constexpr auto Known = QLatin1String("known");
inline constexpr auto DnsNames = QLatin1String("dnsNames");
inline constexpr auto IpAddresses = QLatin1String("ipAddresses");
inline constexpr auto NameSource = QLatin1String("nameSource");
inline constexpr auto SourceAddress = QLatin1String("sourceAddress");
inline constexpr auto Csr = QLatin1String("csr");
inline constexpr auto Spki = QLatin1String("spki");
inline constexpr auto RenewedSerial = QLatin1String("renewedSerial");
inline constexpr auto AffectedSerials = QLatin1String("affectedSerials");
inline constexpr auto CreatedAt = QLatin1String("createdAt");
inline constexpr auto StateChangedAt = QLatin1String("stateChangedAt");
inline constexpr auto Approver = QLatin1String("approver");
inline constexpr auto Serial = QLatin1String("serial");
inline constexpr auto Chain = QLatin1String("chain");
inline constexpr auto Name = QLatin1String("name");
inline constexpr auto ExpiresAt = QLatin1String("expiresAt");
inline constexpr auto Names = QLatin1String("names");
inline constexpr auto RenewedAt = QLatin1String("renewedAt");
} // namespace Keys

constexpr int RequestMemberCount = 19;
constexpr int PreApprovalMemberCount = 4;
constexpr int RenewalMemberCount = 3;
constexpr qint64 MaximumTime = 253402300799LL; // 9999-12-31T23:59:59Z
constexpr qint64 MaximumNumber = 0x7fffffff;
constexpr int MaximumAffectedSerials = 64;
constexpr int MaximumApproverLength = PkiIssueLog::MaximumApproverLength;



std::optional<qint64> integerOf(const QJsonValue& value, qint64 minimum, qint64 maximum)
{
	if (value.isDouble() == false)
	{
		return std::nullopt;
	}

	const auto number = value.toDouble();
	if (std::isfinite(number) == false || std::floor(number) != number || number < double(minimum) ||
		number > double(maximum))
	{
		return std::nullopt;
	}

	return qint64(number);
}



bool isHex64(const QString& text)
{
	if (text.size() != 64)
	{
		return false;
	}
	return std::all_of(text.begin(), text.end(), [](QChar c) {
		return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f');
	});
}



bool isSafeText(const QString& text, int maximumLength)
{
	if (text.size() > maximumLength)
	{
		return false;
	}
	return std::none_of(text.begin(), text.end(), [](QChar c) {
		const auto category = c.category();
		return category == QChar::Other_Control || category == QChar::Other_Format ||
			category == QChar::Other_Surrogate || category == QChar::Other_NotAssigned ||
			category == QChar::Separator_Line || category == QChar::Separator_Paragraph;
	});
}



bool isName(const QString& name)
{
	return name.isEmpty() == false &&
		(PkiIssueLog::normalizedDnsName(name) == name || PkiIssueLog::normalizedIpAddress(name) == name);
}



std::optional<QStringList> stringList(const QJsonValue& value, int maximumCount,
									  const std::function<bool(const QString&)>& isValid)
{
	if (value.isArray() == false)
	{
		return std::nullopt;
	}

	const auto array = value.toArray();
	if (array.size() > maximumCount)
	{
		return std::nullopt;
	}

	QStringList list;
	for (const auto& element : array)
	{
		if (element.isString() == false || isValid(element.toString()) == false || list.contains(element.toString()))
		{
			return std::nullopt;
		}
		list.append(element.toString());
	}

	return list;
}



std::optional<PkiRequest::State> stateFromName(const QString& name)
{
	for (const auto state : {PkiRequest::State::Pending, PkiRequest::State::Issued, PkiRequest::State::Denied,
							 PkiRequest::State::Expired})
	{
		if (PkiRequest::stateName(state) == name)
		{
			return state;
		}
	}
	return std::nullopt;
}



std::optional<PkiRequest::Kind> kindFromName(const QString& name)
{
	for (const auto kind : {PkiRequest::Kind::New, PkiRequest::Kind::Replace, PkiRequest::Kind::Renew})
	{
		if (PkiRequest::kindName(kind) == name)
		{
			return kind;
		}
	}
	return std::nullopt;
}



std::optional<PkiIssueLogEntry::NameSource> nameSourceFromName(const QString& name)
{
	using NameSource = PkiIssueLogEntry::NameSource;
	for (const auto source : {NameSource::Directory, NameSource::Dns, NameSource::MulticastDns,
							  NameSource::ReverseDns, NameSource::Admin, NameSource::Local})
	{
		if (PkiIssueLogEntry::nameSourceName(source) == name)
		{
			return source;
		}
	}
	return std::nullopt;
}



QJsonArray toArray(const QStringList& list)
{
	return QJsonArray::fromStringList(list);
}



std::optional<PkiRequest> parseRequest(const QJsonValue& value)
{
	if (value.isObject() == false)
	{
		return std::nullopt;
	}
	const auto object = value.toObject();
	if (object.size() != RequestMemberCount)
	{
		return std::nullopt;
	}

	const auto string = [&object](QLatin1String key) -> std::optional<QString> {
		const auto member = object.value(key);
		return member.isString() ? std::optional(member.toString()) : std::nullopt;
	};

	const auto number = integerOf(object.value(Keys::Number), 1, MaximumNumber);
	const auto idHash = string(Keys::IdHash);
	const auto state = stateFromName(string(Keys::State).value_or(QString{}));
	const auto kind = kindFromName(string(Keys::Kind).value_or(QString{}));
	const auto hostname = string(Keys::Hostname);
	const auto known = object.value(Keys::Known);
	const auto dnsNames = stringList(object.value(Keys::DnsNames), PkiIssueLog::MaximumNamesPerEntry, [](const QString& name) {
		return PkiIssueLog::normalizedDnsName(name) == name && name.isEmpty() == false;
	});
	const auto ipAddresses = stringList(object.value(Keys::IpAddresses), PkiIssueLog::MaximumNamesPerEntry, [](const QString& address) {
		return PkiIssueLog::normalizedIpAddress(address) == address && address.isEmpty() == false;
	});
	const auto nameSource = nameSourceFromName(string(Keys::NameSource).value_or(QString{}));
	const auto sourceAddress = string(Keys::SourceAddress);
	const auto csr = string(Keys::Csr);
	const auto spki = string(Keys::Spki);
	const auto renewedSerial = string(Keys::RenewedSerial);
	const auto affectedSerials = stringList(object.value(Keys::AffectedSerials), MaximumAffectedSerials, [](const QString& serial) {
		return serial.isEmpty() == false && PkiIssueLog::normalizedSerial(serial) == serial;
	});
	const auto createdAt = integerOf(object.value(Keys::CreatedAt), 0, MaximumTime);
	const auto stateChangedAt = integerOf(object.value(Keys::StateChangedAt), 0, MaximumTime);
	const auto approver = string(Keys::Approver);
	const auto serial = string(Keys::Serial);
	const auto chain = string(Keys::Chain);

	if (number.has_value() == false || idHash.has_value() == false || isHex64(*idHash) == false ||
		state.has_value() == false || kind.has_value() == false ||
		hostname.has_value() == false || PkiIssueLog::normalizedDnsName(*hostname) != *hostname ||
		(hostname->isEmpty() && *kind != PkiRequest::Kind::Renew) ||
		known.isBool() == false || dnsNames.has_value() == false || ipAddresses.has_value() == false ||
		dnsNames->size() + ipAddresses->size() < 1 ||
		dnsNames->size() + ipAddresses->size() > PkiIssueLog::MaximumNamesPerEntry ||
		nameSource.has_value() == false ||
		sourceAddress.has_value() == false || PkiIssueLog::normalizedIpAddress(*sourceAddress) != *sourceAddress ||
		csr.has_value() == false ||
		PkiEnrollmentProtocol::isSinglePemBlock(csr->toLatin1(), "CERTIFICATE REQUEST", PkiEnrollmentProtocol::MaximumPemSize) == false ||
		spki.has_value() == false || isHex64(*spki) == false ||
		renewedSerial.has_value() == false || PkiIssueLog::normalizedSerial(*renewedSerial) != *renewedSerial ||
		(*kind == PkiRequest::Kind::Renew) == renewedSerial->isEmpty() ||
		affectedSerials.has_value() == false ||
		createdAt.has_value() == false || stateChangedAt.has_value() == false || *stateChangedAt < *createdAt ||
		approver.has_value() == false || isSafeText(*approver, MaximumApproverLength) == false ||
		serial.has_value() == false || PkiIssueLog::normalizedSerial(*serial) != *serial ||
		(*state == PkiRequest::State::Issued) == serial->isEmpty() ||
		chain.has_value() == false || chain->size() > PkiEnrollmentProtocol::MaximumChainPemSize ||
		(chain->isEmpty() == false &&
		 (*state != PkiRequest::State::Issued || chain->startsWith(QLatin1String("-----BEGIN CERTIFICATE-----")) == false)))
	{
		return std::nullopt;
	}

	PkiRequest request;
	request.number = int(*number);
	request.idHash = *idHash;
	request.state = *state;
	request.kind = *kind;
	request.hostname = *hostname;
	request.known = known.toBool();
	request.dnsNames = *dnsNames;
	request.ipAddresses = *ipAddresses;
	request.nameSource = *nameSource;
	request.sourceAddress = *sourceAddress;
	request.csr = csr->toLatin1();
	request.spki = *spki;
	request.renewedSerial = *renewedSerial;
	request.affectedSerials = *affectedSerials;
	request.createdAt = *createdAt;
	request.stateChangedAt = *stateChangedAt;
	request.approver = *approver;
	request.serial = *serial;
	request.chain = chain->toLatin1();
	return request;
}



QJsonObject toObject(const PkiRequest& request)
{
	return {
		{Keys::Number, request.number},
		{Keys::IdHash, request.idHash},
		{Keys::State, PkiRequest::stateName(request.state)},
		{Keys::Kind, PkiRequest::kindName(request.kind)},
		{Keys::Hostname, request.hostname},
		{Keys::Known, request.known},
		{Keys::DnsNames, toArray(request.dnsNames)},
		{Keys::IpAddresses, toArray(request.ipAddresses)},
		{Keys::NameSource, PkiIssueLogEntry::nameSourceName(request.nameSource)},
		{Keys::SourceAddress, request.sourceAddress},
		{Keys::Csr, QString::fromLatin1(request.csr)},
		{Keys::Spki, request.spki},
		{Keys::RenewedSerial, request.renewedSerial},
		{Keys::AffectedSerials, toArray(request.affectedSerials)},
		{Keys::CreatedAt, request.createdAt},
		{Keys::StateChangedAt, request.stateChangedAt},
		{Keys::Approver, request.approver},
		{Keys::Serial, request.serial},
		{Keys::Chain, QString::fromLatin1(request.chain)},
	};
}

} // namespace PkiRequestStorePrivate



QString PkiRequest::stateName(State state)
{
	switch (state)
	{
	case State::Pending: return QStringLiteral("pending");
	case State::Issued: return QStringLiteral("issued");
	case State::Denied: return QStringLiteral("denied");
	case State::Expired: return QStringLiteral("expired");
	}
	return {};
}



QString PkiRequest::kindName(Kind kind)
{
	switch (kind)
	{
	case Kind::New: return QStringLiteral("new");
	case Kind::Replace: return QStringLiteral("replace");
	case Kind::Renew: return QStringLiteral("renew");
	}
	return {};
}



std::optional<PkiRequestStore> PkiRequestStore::parse(Veyon::Crypto::ByteView json)
{
	using namespace PkiRequestStorePrivate;

	if (json.size() > MaximumEncodedSize)
	{
		return std::nullopt;
	}

	QJsonParseError error;
	const auto document = QJsonDocument::fromJson(QByteArray::fromRawData(json.data(), json.size()), &error);
	if (error.error != QJsonParseError::NoError || document.isObject() == false)
	{
		return std::nullopt;
	}

	const auto object = document.object();
	const auto version = integerOf(object.value(Keys::Version), Version, Version);
	const auto nextNumber = integerOf(object.value(Keys::NextNumber), 1, MaximumNumber);
	const auto requests = object.value(Keys::Requests);
	const auto preApprovals = object.value(Keys::PreApprovals);
	const auto renewals = object.value(Keys::Renewals);
	const auto idKey = object.value(Keys::IdKey);
	if (object.size() != 6 || version.has_value() == false || nextNumber.has_value() == false ||
		idKey.isString() == false || (idKey.toString().isEmpty() == false && isHex64(idKey.toString()) == false) ||
		requests.isArray() == false || requests.toArray().size() > MaximumRequests ||
		preApprovals.isArray() == false || preApprovals.toArray().size() > MaximumPreApprovals ||
		renewals.isArray() == false || renewals.toArray().size() > MaximumRenewalRecords)
	{
		return std::nullopt;
	}

	PkiRequestStore store;
	store.m_nextNumber = int(*nextNumber);
	store.m_idKey = idKey.toString();

	QSet<int> numbers;
	QSet<QString> idHashes;
	QSet<QString> keys;
	int pending = 0;
	for (const auto& value : requests.toArray())
	{
		const auto request = parseRequest(value);
		if (request.has_value() == false || request->number >= store.m_nextNumber ||
			numbers.contains(request->number) || idHashes.contains(request->idHash) || keys.contains(request->spki))
		{
			return std::nullopt;
		}
		numbers.insert(request->number);
		idHashes.insert(request->idHash);
		keys.insert(request->spki);
		pending += request->state == PkiRequest::State::Pending ? 1 : 0;
		store.m_requests.append(*request);
	}
	if (pending > MaximumPendingRequests)
	{
		return std::nullopt;
	}

	for (const auto& value : preApprovals.toArray())
	{
		const auto preApproval = value.toObject();
		const auto name = preApproval.value(Keys::Name);
		const auto approver = preApproval.value(Keys::Approver);
		const auto createdAt = integerOf(preApproval.value(Keys::CreatedAt), 0, MaximumTime);
		const auto expiresAt = integerOf(preApproval.value(Keys::ExpiresAt), 0, MaximumTime);
		if (value.isObject() == false || preApproval.size() != PreApprovalMemberCount ||
			name.isString() == false || isName(name.toString()) == false ||
			approver.isString() == false || approver.toString().isEmpty() ||
			isSafeText(approver.toString(), MaximumApproverLength) == false ||
			createdAt.has_value() == false || expiresAt.has_value() == false || *expiresAt <= *createdAt)
		{
			return std::nullopt;
		}
		store.m_preApprovals.append({name.toString(), approver.toString(), *createdAt, *expiresAt});
	}

	for (const auto& value : renewals.toArray())
	{
		const auto renewal = value.toObject();
		const auto names = stringList(renewal.value(Keys::Names), PkiIssueLog::MaximumNamesPerEntry, isName);
		const auto sourceAddress = renewal.value(Keys::SourceAddress);
		const auto renewedAt = integerOf(renewal.value(Keys::RenewedAt), 0, MaximumTime);
		if (value.isObject() == false || renewal.size() != RenewalMemberCount ||
			names.has_value() == false || names->isEmpty() ||
			sourceAddress.isString() == false || sourceAddress.toString().isEmpty() ||
			PkiIssueLog::normalizedIpAddress(sourceAddress.toString()) != sourceAddress.toString() ||
			renewedAt.has_value() == false)
		{
			return std::nullopt;
		}
		store.m_renewals.append({*names, sourceAddress.toString(), *renewedAt});
	}

	return store;
}



QByteArray PkiRequestStore::toJson() const
{
	using namespace PkiRequestStorePrivate;

	QJsonArray requests;
	for (const auto& request : m_requests)
	{
		requests.append(toObject(request));
	}

	QJsonArray preApprovals;
	for (const auto& preApproval : m_preApprovals)
	{
		preApprovals.append(QJsonObject{
			{Keys::Name, preApproval.name},
			{Keys::Approver, preApproval.approver},
			{Keys::CreatedAt, preApproval.createdAt},
			{Keys::ExpiresAt, preApproval.expiresAt},
		});
	}

	QJsonArray renewals;
	for (const auto& renewal : m_renewals)
	{
		renewals.append(QJsonObject{
			{Keys::Names, toArray(renewal.names)},
			{Keys::SourceAddress, renewal.sourceAddress},
			{Keys::RenewedAt, renewal.renewedAt},
		});
	}

	return QJsonDocument(QJsonObject{
							 {Keys::Version, Version},
							 {Keys::NextNumber, m_nextNumber},
							 {Keys::IdKey, m_idKey},
							 {Keys::Requests, requests},
							 {Keys::PreApprovals, preApprovals},
							 {Keys::Renewals, renewals},
						 })
		.toJson(QJsonDocument::Compact);
}



PkiRequest* PkiRequestStore::requestByIdHash(const QString& idHash)
{
	const auto it = std::find_if(m_requests.begin(), m_requests.end(),
								 [&idHash](const PkiRequest& request) { return request.idHash == idHash; });
	return it != m_requests.end() ? &*it : nullptr;
}



PkiRequest* PkiRequestStore::requestByNumber(int number)
{
	const auto it = std::find_if(m_requests.begin(), m_requests.end(),
								 [number](const PkiRequest& request) { return request.number == number; });
	return it != m_requests.end() ? &*it : nullptr;
}



PkiRequest* PkiRequestStore::requestBySpki(const QString& spki)
{
	const auto it = std::find_if(m_requests.begin(), m_requests.end(),
								 [&spki](const PkiRequest& request) { return request.spki == spki; });
	return it != m_requests.end() ? &*it : nullptr;
}



int PkiRequestStore::pendingCount() const
{
	return int(std::count_if(m_requests.begin(), m_requests.end(),
							 [](const PkiRequest& request) { return request.state == PkiRequest::State::Pending; }));
}



int PkiRequestStore::pendingCountForSource(const QString& sourceAddress) const
{
	return int(std::count_if(m_requests.begin(), m_requests.end(), [&sourceAddress](const PkiRequest& request) {
		return request.state == PkiRequest::State::Pending && request.sourceAddress == sourceAddress;
	}));
}



int PkiRequestStore::pendingCountForPrefix(const QString& prefix) const
{
	if (prefix.isEmpty())
	{
		return 0;
	}
	return int(std::count_if(m_requests.begin(), m_requests.end(), [&prefix](const PkiRequest& request) {
		return request.state == PkiRequest::State::Pending && prefixKey(request.sourceAddress) == prefix;
	}));
}



QString PkiRequestStore::prefixKey(const QString& sourceAddress, const QString& scopeId)
{
	QHostAddress address(sourceAddress);
	address.setScopeId({});
	if (address.protocol() != QAbstractSocket::IPv6Protocol)
	{
		return {};
	}

	bool isMappedIpv4 = false;
	if (address.toIPv4Address(&isMappedIpv4); isMappedIpv4)
	{
		return {};
	}

	if (address.isLinkLocal())
	{
		return scopeId.isEmpty() ? QStringLiteral("fe80::/64") : QStringLiteral("fe80::/64%") + scopeId;
	}

	auto bytes = address.toIPv6Address();
	for (int i = 8; i < 16; ++i)
	{
		bytes[i] = 0;
	}
	return QHostAddress(bytes).toString() + QStringLiteral("/64");
}



std::optional<int> PkiRequestStore::addRequest(PkiRequest request)
{
	using namespace PkiRequestStorePrivate;

	if (m_nextNumber >= MaximumNumber || requestByIdHash(request.idHash) || requestBySpki(request.spki))
	{
		return std::nullopt;
	}

	if (request.state == PkiRequest::State::Pending &&
		(pendingCount() >= MaximumPendingRequests ||
		 pendingCountForSource(request.sourceAddress) >= MaximumPendingRequestsPerSource ||
		 pendingCountForPrefix(prefixKey(request.sourceAddress)) >= MaximumPendingRequestsPerPrefix))
	{
		return std::nullopt;
	}

	request.number = m_nextNumber;

	// validate through the parser, so that only storable requests are added
	if (parseRequest(toObject(request)).has_value() == false)
	{
		return std::nullopt;
	}

	const auto removeOldestFinal = [this]() {
		auto oldest = m_requests.end();
		for (auto it = m_requests.begin(); it != m_requests.end(); ++it)
		{
			if (it->isFinal() && (oldest == m_requests.end() || it->stateChangedAt < oldest->stateChangedAt))
			{
				oldest = it;
			}
		}
		if (oldest == m_requests.end())
		{
			return false;
		}
		m_requests.erase(oldest);
		return true;
	};

	while (m_requests.size() >= MaximumRequests)
	{
		if (removeOldestFinal() == false)
		{
			return std::nullopt;
		}
	}

	m_requests.append(request);
	++m_nextNumber;

	if (shrinkToFit() == false)
	{
		m_requests.removeLast();
		--m_nextNumber;
		return std::nullopt;
	}

	return request.number;
}



bool PkiRequestStore::shrinkToFit()
{
	while (toJson().size() > MaximumEncodedSize)
	{
		auto oldest = m_requests.end();
		for (auto it = m_requests.begin(); it != m_requests.end(); ++it)
		{
			if (it->isFinal() && (oldest == m_requests.end() || it->stateChangedAt < oldest->stateChangedAt))
			{
				oldest = it;
			}
		}
		if (oldest == m_requests.end())
		{
			return false;
		}
		m_requests.erase(oldest);
	}

	return true;
}



void PkiRequestStore::applyExpiry(qint64 now)
{
	for (auto& request : m_requests)
	{
		if (request.state == PkiRequest::State::Pending && now - request.createdAt >= PendingLifetimeSeconds)
		{
			request.state = PkiRequest::State::Expired;
			request.stateChangedAt = qMax(request.createdAt, now);
		}
		if (request.state == PkiRequest::State::Issued && request.chain.isEmpty() == false &&
			now - request.stateChangedAt >= ChainRetentionSeconds)
		{
			request.chain.clear();
		}
	}

	m_requests.erase(std::remove_if(m_requests.begin(), m_requests.end(),
									[now](const PkiRequest& request) {
		return request.isFinal() && now - request.stateChangedAt >= FinalRetentionSeconds;
	}),
					 m_requests.end());

	m_preApprovals.erase(std::remove_if(m_preApprovals.begin(), m_preApprovals.end(),
										[now](const PkiPreApproval& preApproval) { return now >= preApproval.expiresAt; }),
						 m_preApprovals.end());

	m_renewals.erase(std::remove_if(m_renewals.begin(), m_renewals.end(),
									[now](const PkiRenewalRecord& renewal) {
		return now - renewal.renewedAt >= RenewalRecordSeconds;
	}),
					 m_renewals.end());
}



bool PkiRequestStore::addPreApproval(const PkiPreApproval& preApproval)
{
	using namespace PkiRequestStorePrivate;

	if (isName(preApproval.name) == false || preApproval.approver.isEmpty() ||
		isSafeText(preApproval.approver, MaximumApproverLength) == false ||
		preApproval.expiresAt <= preApproval.createdAt || preApproval.createdAt < 0 || preApproval.expiresAt > MaximumTime)
	{
		return false;
	}

	m_preApprovals.erase(std::remove_if(m_preApprovals.begin(), m_preApprovals.end(),
										[&preApproval](const PkiPreApproval& other) { return other.name == preApproval.name; }),
						 m_preApprovals.end());
	if (m_preApprovals.size() >= MaximumPreApprovals)
	{
		return false;
	}

	m_preApprovals.append(preApproval);
	return true;
}



std::optional<PkiPreApproval> PkiRequestStore::takePreApproval(const QStringList& names, qint64 now)
{
	for (auto it = m_preApprovals.begin(); it != m_preApprovals.end(); ++it)
	{
		if (names.contains(it->name) && now >= it->createdAt && now < it->expiresAt)
		{
			const auto preApproval = *it;
			m_preApprovals.erase(it);
			return preApproval;
		}
	}

	return std::nullopt;
}



void PkiRequestStore::addRenewal(const PkiRenewalRecord& record)
{
	using namespace PkiRequestStorePrivate;

	if (record.names.isEmpty() || record.names.size() > PkiIssueLog::MaximumNamesPerEntry ||
		std::all_of(record.names.begin(), record.names.end(), isName) == false ||
		PkiIssueLog::normalizedIpAddress(record.sourceAddress) != record.sourceAddress || record.sourceAddress.isEmpty() ||
		record.renewedAt < 0 || record.renewedAt > MaximumTime)
	{
		return;
	}

	if (m_renewals.size() >= MaximumRenewalRecords)
	{
		m_renewals.removeFirst();
	}
	m_renewals.append(record);
}



QList<PkiRenewalRecord> PkiRequestStore::renewalsFromOtherSources(const QStringList& names, const QString& sourceAddress,
																  qint64 since) const
{
	QList<PkiRenewalRecord> records;
	for (const auto& record : m_renewals)
	{
		if (record.renewedAt >= since && record.sourceAddress != sourceAddress &&
			std::any_of(names.begin(), names.end(), [&record](const QString& name) { return record.names.contains(name); }))
		{
			records.append(record);
		}
	}
	return records;
}



QString PkiRequestStore::idHash(const QString& id)
{
	const auto digest = Veyon::Crypto::Hash::sha256(id.toLatin1());
	return digest.has_value() ? QString::fromLatin1(digest->toHex()) : QString{};
}



QString PkiRequestStore::requestId(const QString& spki)
{
	if (m_idKey.isEmpty())
	{
		const auto key = Veyon::Crypto::Random::hex(32);
		if (key.has_value() == false)
		{
			return {};
		}
		m_idKey = *key;
	}

	const auto mac = Veyon::Crypto::Hmac::sha256(QByteArray::fromHex(m_idKey.toLatin1()), spki.toLatin1());
	if (mac.has_value() == false)
	{
		return {};
	}

	return QString::fromLatin1(mac->left(PkiEnrollmentProtocol::RequestIdSize / 2).toHex());
}
