// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFile>
#include <QJsonDocument>
#include <QSettings>
#include <QSignalBlocker>

#include "Configuration/LocalStore.h"
#include "Configuration/Property.h"
#include "Configuration/SecretPropertyRegistry.h"
#include "ConfigurationManager.h"
#include "PkiAuthorityOperations.h"
#include "PkiLocalAuthority.h"
#include "SecretInputOutput.h"
#include "SecretStore.h"
#include "TlsDefaultHostCertificate.h"
#include "VeyonConfiguration.h"
#include "pki/PkiEnrollmentClient.h"
#include "pki/TlsClientPolicy.h"
#include "pki/TlsConfiguration.h"
#include "pki/TlsPeerVerifier.h"
#include "pki/TlsPinCollector.h"
#include "platform/Platform.h"
#include "platform/UserFunctions.h"


PkiAuthorityOperations::PkiAuthorityOperations(PkiAuthority::Clock clock) :
	m_authority(clock),
	m_clock(clock),
	m_configurationWriter(&PkiAuthorityOperations::writeSystemConfiguration),
	m_revokedSerialsWriter(&PkiAuthorityOperations::writeRevokedSerialsToSystemConfiguration),
	m_revokedSerialsReader(&PkiAuthorityOperations::readRevokedSerialsFromSystemConfiguration),
	m_configurationWritable(&PkiAuthorityOperations::isSystemConfigurationWritable)
{
}



QDateTime PkiAuthorityOperations::now() const
{
	return m_clock ? m_clock() : QDateTime::currentDateTimeUtc();
}



PkiAuthorityOperations::Result PkiAuthorityOperations::checkPrivileges()
{
	if (SecretStore::isAvailable() == false)
	{
		return {Status::InsufficientPrivileges,
				tr("The certificate authority can only be managed with administrator privileges.")};
	}

	return {};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::checkCaHost()
{
	const auto privileges = checkPrivileges();
	if (privileges.isOk() == false)
	{
		return privileges;
	}

	const auto isCaHost = TlsConfiguration::isCaHost();
	if (isCaHost.has_value() == false)
	{
		return {Status::Failed, tr("The secure secret storage can't be read. Please check the log file for details.")};
	}
	if (*isCaHost == false)
	{
		return {Status::NotCaHost, tr("This computer is not the certificate authority.")};
	}

	return {};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::checkConfigurationWritable() const
{
	if (m_configurationWritable() == false)
	{
		return {Status::InsufficientPrivileges, tr("Writing the configuration requires administrator privileges.")};
	}

	return {};
}



bool PkiAuthorityOperations::isSystemConfigurationWritable()
{
	return Configuration::LocalStore(Configuration::Store::Scope::System).isWritable();
}



QString PkiAuthorityOperations::approver()
{
	auto name = TlsPinCollector::printable(
					VeyonCore::platform().userFunctions().queryCurrentUserProperty(
						Veyon::Platform::UserFunctions::UserProperty::LoginName))
					.trimmed()
					.left(PkiIssueLog::MaximumApproverLength);
	// a reserved approver of automatic issuance ("auto", "renew", "local") is refused by
	// checkApprover() instead of being mapped to another name
	if (name.isEmpty())
	{
		return QStringLiteral("admin");
	}

	return name;
}



PkiAuthorityOperations::Result PkiAuthorityOperations::setEnrollmentWindow(int hours, bool acceptClock)
{
	if (hours != 0 && (hours < MinimumWindowHours || hours > MaximumWindowHours))
	{
		return fail(Status::InvalidArguments,
					tr("The enrollment window can be opened for %1 to %2 hours.").arg(MinimumWindowHours).arg(MaximumWindowHours));
	}
	if (hours > 0 && acceptClock && m_authority.acceptClock() == false)
	{
		return authorityError(tr("Could not open the enrollment window"));
	}
	if (hours > 0 && m_authority.isClockRolledBack())
	{
		return fail(Status::Failed, tr("The clock of this computer is earlier than the newest issued certificate. "
									   "Correct the clock before opening the enrollment window."));
	}

	// opening and closing invalidate the tokens of earlier windows (06-pki.md §5)
	if (hours > 0)
	{
		const auto generation = [this]() {
			const auto state = m_authority.state();
			return state.has_value() ? std::optional<qint64>(state->tokenGeneration) : std::nullopt;
		};
		const auto generationBefore = generation();
		auto token = m_authority.openEnrollmentWindow(qint64(hours) * 60 * 60);
		if (token.has_value() == false)
		{
			// the window has been opened (new token generation), only the token couldn't be created
			const auto generationAfter = generation();
			if (generationBefore.has_value() && generationAfter.has_value() && *generationAfter != *generationBefore &&
				m_authority.isEnrollmentWindowOpen())
			{
				vInfo() << "pki: enrollment window opened for" << hours << "h, all enrollment tokens revoked";
				return authorityError(tr("The enrollment window is open, but no enrollment token could be created "
										 "(trust bundles can't be exported until this is fixed)"));
			}
			return authorityError(tr("Could not open the enrollment window"));
		}
		token->fill(0);
	}
	else if (m_authority.closeEnrollmentWindow() == false)
	{
		return authorityError(tr("Could not close the enrollment window"));
	}

	vInfo() << "pki: enrollment window" << (hours > 0 ? QStringLiteral("opened for %1 h").arg(hours) : QStringLiteral("closed"));

	return {};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::setPolicy(PkiState::Policy policy)
{
	if (m_authority.updateState([policy](PkiState& state) {
		state.policy = policy;
		return true;
	}) == false)
	{
		return authorityError(tr("Could not change the enrollment policy"));
	}

	vInfo() << "pki: enrollment policy" << PkiState::policyName(policy);

	return {};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::revokeAllTokens()
{
	auto exhausted = false;
	if (m_authority.updateState([&exhausted](PkiState& state) {
		if (state.tokenGeneration >= PkiState::MaximumTokenGeneration)
		{
			exhausted = true;
			return false;
		}
		state.revokeEnrollmentTokens();
		return true;
	}) == false)
	{
		return exhausted ? fail(Status::Failed, tr("No further token generation is available.")) : authorityError(tr("Could not revoke the enrollment tokens"));
	}

	vInfo() << "pki: all enrollment tokens revoked";

	return {};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::checkApprover() const
{
	const auto user = approver();
	if (PkiAuthority::isReservedApprover(user))
	{
		return fail(Status::Failed, tr("The user name \"%1\" is reserved for the certificates the enrollment server "
									   "issues itself. Log on with another user account to approve, deny or "
									   "pre-approve requests.")
										.arg(user));
	}

	return {};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::approveRequest(int number, const std::optional<QStringList>& dnsNames,
																	  const std::optional<QList<QHostAddress>>& ipAddresses,
																	  QStringList* revokedSerials)
{
	if (const auto check = checkApprover(); check.isOk() == false)
	{
		return check;
	}

	const auto validityDays = qBound(PkiAuthority::MinimumValidityDays, VeyonCore::config().tlsEnrollmentCertValidityDays(),
									 PkiAuthority::MaximumValidityDays);
	const auto result = m_authority.approveRequest(number, approver(), dnsNames, ipAddresses, validityDays);
	if (result.has_value() == false)
	{
		return authorityError(tr("Could not approve request %1").arg(number));
	}

	if (revokedSerials)
	{
		*revokedSerials = result->revokedSerials;
	}

	if (result->revokedSerials.isEmpty() == false)
	{
		return writeRevokedSerials();
	}

	return {};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::denyRequest(int number)
{
	if (const auto check = checkApprover(); check.isOk() == false)
	{
		return check;
	}

	if (m_authority.denyRequest(number, approver()) == false)
	{
		return authorityError(tr("Could not deny request %1").arg(number));
	}

	return {};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::resetHost(const QString& name)
{
	const auto normalizedName = TlsPeerVerifier::normalizedHost(name);
	if (normalizedName.isEmpty())
	{
		return fail(Status::InvalidArguments, tr("Invalid computer name or address \"%1\".").arg(TlsPinCollector::printable(name)));
	}

	if (const auto check = checkApprover(); check.isOk() == false)
	{
		return check;
	}

	if (m_authority.addPreApproval(normalizedName, approver()) == false)
	{
		return authorityError(tr("Could not pre-approve %1").arg(normalizedName));
	}

	return {};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::revokeAndResetHost(const QString& name, QStringList* revokedSerials)
{
	auto result = checkApprover();
	if (result.isOk())
	{
		result = revoke(name, revokedSerials);
	}
	if (result.isOk())
	{
		result = resetHost(name);
	}
	return result;
}



PkiAuthorityOperations::Result PkiAuthorityOperations::revokeAndResetKeyTheftHost(const PkiState::KeyTheftAlarm& alarm,
																				  QStringList* revokedSerials)
{
	const auto name = TlsPeerVerifier::normalizedHost(alarm.names.value(0));
	if (name.isEmpty())
	{
		return fail(Status::InvalidArguments, tr("The alarm names no computer."));
	}

	// before revoking: a refused approver would leave the host revoked without pre-approval
	if (const auto check = checkApprover(); check.isOk() == false)
	{
		return check;
	}

	const auto log = m_authority.issueLog();
	if (log.has_value() == false)
	{
		return authorityError(tr("Could not read the issue log"));
	}
	const auto inLog = [&log](const std::function<bool(const PkiIssueLogEntry&)>& predicate) {
		return std::any_of(log->entries().cbegin(), log->entries().cend(), predicate);
	};

	QStringList revoked;
	const auto add = [&revoked](const QStringList& serials) {
		for (const auto& serial : serials)
		{
			if (serial.isEmpty() == false && revoked.contains(serial) == false)
			{
				revoked.append(serial);
			}
		}
	};
	for (const auto& alarmName : alarm.names)
	{
		const auto host = TlsPeerVerifier::normalizedHost(alarmName);
		if (host.isEmpty() || inLog([&host](const PkiIssueLogEntry& entry) {
				return entry.dnsNames.contains(host) || entry.ipAddresses.contains(host);
			}) == false)
		{
			continue;
		}
		const auto newlyRevoked = m_authority.revokeHost(host);
		if (newlyRevoked.has_value() == false)
		{
			const auto error = authorityError(tr("Could not revoke %1").arg(host));
			// what has been revoked so far reaches the masters anyway
			writeRevokedSerials({alarm.serial, alarm.currentSerial});
			return error;
		}
		add(*newlyRevoked);
	}
	for (const auto& serial : {alarm.serial, alarm.currentSerial})
	{
		if (serial.isEmpty() == false && inLog([&serial](const PkiIssueLogEntry& entry) { return entry.serial == serial; }))
		{
			const auto newlyRevoked = m_authority.revokeSerial(serial);
			if (newlyRevoked.has_value() == false)
			{
				const auto error = authorityError(tr("Could not revoke %1").arg(serial));
				writeRevokedSerials({alarm.serial, alarm.currentSerial});
				return error;
			}
			add(*newlyRevoked);
		}
	}

	const QStringList alarmSerials{alarm.serial, alarm.currentSerial};
	if (auto result = writeRevokedSerials(alarmSerials); result.isOk() == false)
	{
		return result;
	}
	add(alarmSerials);
	if (revokedSerials)
	{
		*revokedSerials = revoked;
	}

	if (auto result = resetHost(name); result.isOk() == false)
	{
		return result;
	}

	const auto alarms = m_authority.keyTheftAlarms();
	const auto stillRaised = alarms.has_value() == false ||
		std::any_of(alarms->cbegin(), alarms->cend(),
					[&alarm](const PkiState::KeyTheftAlarm& other) { return other.serial == alarm.serial; });
	if (stillRaised)
	{
		return acknowledgeKeyTheftAlarm(alarm.serial);
	}

	return {};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::acknowledgeKeyTheftAlarm(const QString& serial)
{
	const auto normalized = PkiIssueLog::normalizedSerial(TlsClientPolicy::normalizedSerialNumber(serial));
	if (normalized.isEmpty())
	{
		return fail(Status::InvalidArguments, tr("Invalid serial \"%1\".").arg(TlsPinCollector::printable(serial)));
	}

	const auto alarms = m_authority.keyTheftAlarms();
	if (alarms.has_value() == false)
	{
		return authorityError(tr("Could not read the key-theft alarms"));
	}
	if (std::none_of(alarms->cbegin(), alarms->cend(),
					 [&normalized](const PkiState::KeyTheftAlarm& alarm) { return alarm.serial == normalized; }))
	{
		return fail(Status::Failed, tr("There is no key-theft alarm for the serial %1.").arg(normalized));
	}

	if (m_authority.acknowledgeKeyTheftAlarm(normalized) == false)
	{
		return authorityError(tr("Could not acknowledge the key-theft alarm"));
	}

	vInfo() << "pki: key-theft alarm for serial" << normalized << "acknowledged by" << approver();

	return {};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::revoke(const QString& serialOrHost, QStringList* revokedSerials)
{
	const auto log = m_authority.issueLog();
	if (log.has_value() == false)
	{
		return authorityError(tr("Could not read the issue log"));
	}

	// a serial of the issue log (lower-case hex without leading zeros, colons allowed), else a host
	auto serial = serialOrHost.trimmed().toLower().remove(QLatin1Char(':'));
	while (serial.size() > 1 && serial.startsWith(QLatin1Char('0')))
	{
		serial.remove(0, 1);
	}
	const auto isSerial = std::any_of(log->entries().cbegin(), log->entries().cend(),
									  [&serial](const PkiIssueLogEntry& entry) { return entry.serial == serial; });

	std::optional<QStringList> newlyRevoked;
	if (isSerial)
	{
		newlyRevoked = m_authority.revokeSerial(serial);
	}
	else if (const auto alarms = m_authority.keyTheftAlarms();
			 alarms.has_value() && std::any_of(alarms->cbegin(), alarms->cend(), [&serial](const PkiState::KeyTheftAlarm& alarm) {
				 return alarm.serial == serial || alarm.currentSerial == serial;
			 }))
	{
		// the superseded or the current serial of a key-theft alarm that the issue log lacks
		// (compacted, restored without issue log): into TLS/RevokedSerials (06-pki.md §9)
		if (revokedSerials)
		{
			*revokedSerials = QStringList{serial};
		}
		return writeRevokedSerials({serial});
	}
	else
	{
		const auto host = TlsPeerVerifier::normalizedHost(serialOrHost);
		if (host.isEmpty())
		{
			return fail(Status::InvalidArguments,
						tr("\"%1\" is neither a serial of the issue log nor a computer name or address.")
							.arg(TlsPinCollector::printable(serialOrHost)));
		}
		const auto hasCertificate = std::any_of(log->entries().cbegin(), log->entries().cend(), [&host](const PkiIssueLogEntry& entry) {
			return entry.dnsNames.contains(host) || entry.ipAddresses.contains(host);
		});
		if (hasCertificate == false)
		{
			return fail(Status::Failed, tr("No certificate has been issued for %1.").arg(host));
		}
		newlyRevoked = m_authority.revokeHost(host);
	}

	if (newlyRevoked.has_value() == false)
	{
		return authorityError(tr("Could not revoke %1").arg(TlsPinCollector::printable(serialOrHost)));
	}

	if (revokedSerials)
	{
		*revokedSerials = *newlyRevoked;
	}

	// also if nothing was newly revoked: TLS/RevokedSerials may lack serials of the issue log
	return writeRevokedSerials();
}



PkiAuthorityOperations::Result PkiAuthorityOperations::writeRevokedSerials(const QStringList& additionalSerials)
{
	// serials missing from a list (normalised comparison)
	const auto withAdditional = [&additionalSerials](QStringList serials) {
		QStringList present;
		present.reserve(serials.size());
		for (const auto& serial : std::as_const(serials))
		{
			present.append(PkiIssueLog::normalizedSerial(TlsClientPolicy::normalizedSerialNumber(serial)));
		}
		for (const auto& serial : additionalSerials)
		{
			// the normalisation of PkiAuthority::effectiveRevokedSerials()
			const auto normalized = PkiIssueLog::normalizedSerial(TlsClientPolicy::normalizedSerialNumber(serial));
			if (normalized.isEmpty() == false && present.contains(normalized) == false)
			{
				present.append(normalized);
				serials.append(normalized);
			}
		}
		return serials;
	};

	// the saved list plus the serials revoked in the issue log: serials added on the page but not
	// applied yet stay pending (Q5)
	const auto stored = m_revokedSerialsReader();
	const auto toStore = stored.has_value() ? m_authority.effectiveRevokedSerials(withAdditional(*stored)) : std::nullopt;
	auto& configuration = VeyonCore::config();
	const auto configured = configuration.tlsRevokedSerials();
	const auto inMemory = m_authority.effectiveRevokedSerials(withAdditional(configured));
	if (toStore.has_value() == false || inMemory.has_value() == false)
	{
		return authorityError(tr("Could not read the revoked certificates"));
	}

	if (*toStore != *stored)
	{
		QString errorString;
		const auto writeResult = m_revokedSerialsWriter(*toStore, errorString);
		if (writeResult != WriteResult::Written)
		{
			return write(writeResult, errorString);
		}
	}

	if (*inMemory != configured)
	{
		if (configured == *stored)
		{
			// saved already: no pending change for the configurator (the page refreshes its list itself)
			const QSignalBlocker blocker(&configuration);
			configuration.setTlsRevokedSerials(*inMemory);
		}
		else
		{
			configuration.setTlsRevokedSerials(*inMemory);
		}
	}

	return {};
}



QStringList PkiAuthorityOperations::pinnedEntriesForNames(const QStringList& names)
{
	QStringList entries;
	for (const auto& entry : VeyonCore::config().tlsPinnedFingerprints())
	{
		const auto pin = TlsClientPolicy::parsePinEntry(entry);
		if (pin.has_value() && names.contains(pin->host) && entries.contains(entry) == false)
		{
			entries.append(entry);
		}
	}
	return entries;
}



QStringList PkiAuthorityOperations::namesOfSerials(const QStringList& serials)
{
	QStringList names;
	const auto log = m_authority.issueLog();
	if (log.has_value() == false)
	{
		return names;
	}
	for (const auto& entry : log->entries())
	{
		if (serials.contains(entry.serial))
		{
			for (const auto& name : entry.dnsNames + entry.ipAddresses)
			{
				if (names.contains(name) == false)
				{
					names.append(name);
				}
			}
		}
	}
	return names;
}



PkiAuthorityOperations::Result PkiAuthorityOperations::compactIssueLog(const QString& name, bool revokeUnexpired,
																	   PkiAuthority::Compaction* compaction)
{
	const auto host = TlsPeerVerifier::normalizedHost(name);
	if (host.isEmpty())
	{
		return fail(Status::InvalidArguments, tr("Invalid computer name or address \"%1\".").arg(TlsPinCollector::printable(name)));
	}

	// the removed serials must not get lost: check before removing them
	if (revokeUnexpired)
	{
		const auto writable = checkConfigurationWritable();
		if (writable.isOk() == false)
		{
			return writable;
		}
	}

	const auto result = m_authority.compactIssueLog(host);
	if (result.has_value() == false)
	{
		return authorityError(tr("Could not remove the superseded certificates of %1 from the issue log").arg(host));
	}

	if (compaction)
	{
		*compaction = *result;
	}

	vInfo() << "pki: removed" << result->removedEntries << "superseded issue log entries of" << host << "-"
			<< result->unexpiredSerials.size() << "of them still valid";

	if (revokeUnexpired && result->unexpiredSerials.isEmpty() == false)
	{
		return writeRevokedSerials(result->unexpiredSerials);
	}

	return {};
}



std::optional<TrustBundle> PkiAuthorityOperations::createTrustBundle(bool withModes, Result* result)
{
	const auto setResult = [result](Result value) {
		if (result)
		{
			*result = std::move(value);
		}
	};

	// fail closed: a bundle of a CA that can't issue certificates only leads to failing enrollments
	if (m_authority.checkCaKey() == false)
	{
		setResult(authorityError(tr("The CA key is missing or doesn't match the CA certificate; restore the CA "
									"from its backup")));
		return std::nullopt;
	}

	const auto& configuration = VeyonCore::config();

	TrustBundle bundle;

	// TLS/CaCertificate if configured: it may hold the next CA as well (rotation, 06-pki.md §11.4)
	const auto configuredCa = configuration.tlsCaCertificate().toUtf8();
	if (configuredCa.trimmed().isEmpty() == false)
	{
		const auto certificates = Veyon::Crypto::Certificate::chainFromPem(configuredCa);
		if (certificates.has_value() == false || certificates->isEmpty())
		{
			setResult(fail(Status::Failed, tr("TLS/CaCertificate is not valid.")));
			return std::nullopt;
		}
		bundle.caCertificates = *certificates;
	}
	else
	{
		const auto caCertificate = m_authority.caCertificate();
		if (caCertificate.has_value() == false)
		{
			setResult(authorityError(tr("Could not read the CA certificate")));
			return std::nullopt;
		}
		bundle.caCertificates = {*caCertificate};
	}

	bundle.enrollmentUrl = TrustBundle::normalizedEnrollmentUrl(configuration.tlsEnrollmentUrl());
	if (bundle.enrollmentUrl.isEmpty())
	{
		setResult(fail(Status::Failed, tr("The enrollment address (TLS/Enrollment/Url) is not set or not valid.")));
		return std::nullopt;
	}

	if (m_authority.isEnrollmentWindowOpen() == false)
	{
		setResult(fail(Status::Failed, tr("The enrollment window is closed. Open it first; the bundle is valid while "
										  "the window is open.")));
		return std::nullopt;
	}

	auto token = m_authority.createEnrollmentToken();
	if (token.has_value() == false)
	{
		setResult(authorityError(tr("Could not create the enrollment token")));
		return std::nullopt;
	}
	bundle.enrollmentToken = Veyon::Crypto::SecureBuffer::fromByteArray(*token);
	token->fill(0);

	bundle.certValidityDays = qBound(int(TrustBundle::MinimumCertValidityDays), configuration.tlsEnrollmentCertValidityDays(),
									 int(TrustBundle::MaximumCertValidityDays));
	bundle.renewBeforeDays = TlsConfiguration::enrollmentRenewBeforeDays(configuration);

	if (withModes)
	{
		bundle.serverMode = TlsConfiguration::serverMode(configuration);
		bundle.clientMode = TlsConfiguration::clientMode(configuration);
	}

	if (bundle.isValid() == false)
	{
		setResult(fail(Status::Failed, tr("The trust bundle is not valid.")));
		return std::nullopt;
	}

	setResult({});
	return bundle;
}



PkiAuthorityOperations::Result PkiAuthorityOperations::importTrustBundle(TrustBundle& bundle)
{
	const auto privileges = checkPrivileges();
	if (privileges.isOk() == false)
	{
		return privileges;
	}
	const auto writable = checkConfigurationWritable();
	if (writable.isOk() == false)
	{
		return writable;
	}

	auto& configuration = VeyonCore::config();

	// the token is stored before the configuration that refers to it (06-pki.md §4); a bundle for
	// another enrollment server without a token removes the previous one
	const auto changesToken = bundle.enrollmentToken.isEmpty() == false ||
		(bundle.enrollmentUrl.isEmpty() == false && bundle.enrollmentUrl != configuration.tlsEnrollmentUrl());
	if (changesToken)
	{
		const auto property = Configuration::Property::find(&configuration, QStringLiteral("Token"), QStringLiteral("TLS/Enrollment"));
		const auto reference = property ? Configuration::SecretPropertyRegistry::ownReference(*property) : Configuration::SecretReference{};
		if (reference.isValid() == false)
		{
			return fail(Status::Failed, tr("The enrollment token can't be saved in the secure secret storage."));
		}
		const auto stored = bundle.enrollmentToken.isEmpty() ? SecretStore::remove(reference.key()) : SecretStore::write(reference.key(), bundle.enrollmentToken);
		if (stored == false)
		{
			return fail(Status::Failed, tr("The enrollment token can't be saved in the secure secret storage. Please "
										   "check the log file for details."));
		}
		property->setVariantValue(reference.toString());
	}

	// replaces the configured CA certificates (06-pki.md §4)
	configuration.setTlsCaCertificate(bundle.caCertificatesPem());
	if (bundle.enrollmentUrl.isEmpty() == false)
	{
		configuration.setTlsEnrollmentUrl(bundle.enrollmentUrl);
	}
	if (bundle.renewBeforeDays.has_value())
	{
		configuration.setTlsEnrollmentRenewBeforeDays(*bundle.renewBeforeDays);
	}
	if (bundle.serverMode.has_value())
	{
		configuration.setTlsServerMode(*bundle.serverMode);
	}
	if (bundle.clientMode.has_value())
	{
		configuration.setTlsClientMode(*bundle.clientMode);
	}

	QString errorString;
	const auto writeResult = m_configurationWriter(errorString);

	vInfo() << "pki: imported trust bundle" << bundle.caCertificates.value(0).spkiFingerprint();

	return write(writeResult, errorString);
}



QString PkiAuthorityOperations::defaultEnrollmentUrl()
{
	const auto identity = TlsDefaultHostCertificate::currentHostIdentity();
	auto host = identity.fullyQualifiedDomainName.isEmpty() ? identity.hostName : identity.fullyQualifiedDomainName;
	host = TlsPeerVerifier::normalizedHost(host);
	if (host.isEmpty())
	{
		return {};
	}

	return TrustBundle::normalizedEnrollmentUrl(
		QStringLiteral("https://%1:%2").arg(host).arg(VeyonCore::config().tlsEnrollmentPort()));
}



PkiAuthorityOperations::Result PkiAuthorityOperations::checkCaCreation()
{
	if (TlsConfiguration::hasEnrollmentServer() == false)
	{
		return fail(Status::Failed, tr("This build of Veyon can't act as certificate authority: it contains no "
									   "enrollment server."));
	}

	const auto privileges = checkPrivileges();
	if (privileges.isOk() == false)
	{
		return privileges;
	}
	const auto writable = checkConfigurationWritable();
	if (writable.isOk() == false)
	{
		return writable;
	}

	const auto isCaHost = TlsConfiguration::isCaHost();
	if (isCaHost.has_value() == false)
	{
		return fail(Status::Failed, tr("The secure secret storage can't be read. Please check the log file for details."));
	}
	if (*isCaHost)
	{
		return fail(Status::Failed, tr("This computer is the certificate authority already."));
	}

	return {};
}



std::optional<qint64> PkiAuthorityOperations::writeVerifiedBackup(const PkiAuthority::PreparedCa& prepared,
																  const QString& fileName, Veyon::Crypto::ByteView passphrase,
																  SecretExport::Kdf kdf, Result* result)
{
	const auto setResult = [result](Result value) {
		if (result)
		{
			*result = std::move(value);
		}
	};

	const auto backup = m_authority.exportCaBackup(prepared, passphrase, kdf);
	if (backup.has_value() == false)
	{
		setResult(authorityError(tr("Could not create the backup")));
		return std::nullopt;
	}

	QString errorString;
	if (SecretInputOutput::writeFile(fileName, QJsonDocument(*backup).toJson(), true, &errorString) == false)
	{
		setResult(fail(Status::Failed, tr("Could not write %1: %2").arg(fileName, errorString)));
		return std::nullopt;
	}

	// what was written, not what was meant to be written
	const auto written = readJsonObjectFile(fileName, MaximumBackupFileSize, &errorString);
	if (written.has_value() == false || m_authority.verifyCaBackup(prepared, *written, passphrase) == false)
	{
		setResult(fail(Status::Failed, tr("The backup %1 could not be verified: %2").arg(fileName, written.has_value() ? m_authority.lastError() : errorString)));
		return std::nullopt;
	}

	setResult({});
	return now().toSecsSinceEpoch();
}



PkiAuthorityOperations::Result PkiAuthorityOperations::createCa(const PkiAuthority::PreparedCa& prepared, qint64 backupVerifiedAt,
																PkiState::Policy policy, const QString& enrollmentUrl)
{
	if (TrustBundle::normalizedEnrollmentUrl(enrollmentUrl).isEmpty())
	{
		return fail(Status::InvalidArguments, tr("The enrollment address \"%1\" is not valid.").arg(TlsPinCollector::printable(enrollmentUrl)));
	}

	const auto check = checkCaCreation();
	if (check.isOk() == false)
	{
		return check;
	}

	if (m_authority.createCa(prepared, backupVerifiedAt, policy).has_value() == false)
	{
		return authorityError(tr("Could not create the certificate authority"));
	}

	return configureCaHost(enrollmentUrl);
}



PkiAuthorityOperations::RestoreResult PkiAuthorityOperations::restoreCaBackup(const QString& fileName,
																			  Veyon::Crypto::ByteView passphrase)
{
	RestoreResult restore;
	restore.result = checkCaCreation();
	if (restore.result.isOk() == false)
	{
		return restore;
	}

	QString errorString;
	const auto document = readJsonObjectFile(fileName, MaximumBackupFileSize, &errorString);
	if (document.has_value() == false)
	{
		restore.result = fail(Status::Failed, tr("Could not read %1: %2").arg(fileName, errorString));
		return restore;
	}

	if (m_authority.importCaBackup(*document, passphrase) == false)
	{
		restore.result = authorityError(tr("Could not restore the certificate authority"));
		return restore;
	}
	restore.imported = true;

	const auto state = m_authority.state();
	restore.issueLogIncomplete = state.has_value() && state->issueLogIncompleteSince > 0;

	// this computer trusts its CA; saving also adds the firewall exception of the enrollment server
	restore.result = configureCaHost(effectiveEnrollmentUrl());
	return restore;
}



PkiAuthorityOperations::Result PkiAuthorityOperations::completeCaHostConfiguration(const QString& fileName,
																				   Veyon::Crypto::ByteView passphrase)
{
	QString errorString;
	const auto document = readJsonObjectFile(fileName, MaximumBackupFileSize, &errorString);
	if (document.has_value() == false)
	{
		return fail(Status::Failed, tr("Could not read %1: %2").arg(fileName, errorString));
	}

	// also records the verified backup
	if (m_authority.verifyCaBackup(*document, passphrase) == false)
	{
		vWarning() << "pki: backup for completing the configuration refused:" << m_authority.lastError();
		return {Status::Failed,
				tr("%1 could not be verified as a backup of the certificate authority of this computer (%2). "
				   "Nothing has been changed.")
					.arg(fileName, m_authority.lastError())};
	}

	return configureCaHost(effectiveEnrollmentUrl());
}



QString PkiAuthorityOperations::effectiveEnrollmentUrl()
{
	const auto configuredUrl = VeyonCore::config().tlsEnrollmentUrl();
	return TrustBundle::normalizedEnrollmentUrl(configuredUrl).isEmpty() ? defaultEnrollmentUrl() : configuredUrl;
}



QString PkiAuthorityOperations::configurationRecoveryHint(const Result& failure, const QString& command)
{
	if (failure.saved)
	{
		return tr("The configuration has been saved, but could not be applied completely (e.g. the firewall "
				  "exception of the enrollment server): fix the problem and apply the configuration again in "
				  "Veyon Configurator.");
	}

	return tr("Fix the problem and run \"%1\" again: it completes the configuration of this certificate "
			  "authority.")
		.arg(command);
}



bool PkiAuthorityOperations::isCaHostConfigured()
{
	auto& configuration = VeyonCore::config();
	if (TrustBundle::normalizedEnrollmentUrl(configuration.tlsEnrollmentUrl()).isEmpty())
	{
		return false;
	}
	const auto caCertificate = m_authority.caCertificate();
	const auto configured = Veyon::Crypto::Certificate::chainFromPem(configuration.tlsCaCertificate().toUtf8());
	return caCertificate.has_value() && configured.has_value() && configured->contains(*caCertificate);
}



PkiAuthorityOperations::Result PkiAuthorityOperations::configureCaHost(const QString& enrollmentUrl)
{
	const auto url = TrustBundle::normalizedEnrollmentUrl(enrollmentUrl);
	if (url.isEmpty())
	{
		return fail(Status::InvalidArguments, tr("The enrollment address \"%1\" is not valid.").arg(TlsPinCollector::printable(enrollmentUrl)));
	}

	const auto caCertificate = m_authority.caCertificate();
	if (caCertificate.has_value() == false)
	{
		return authorityError(tr("Could not read the CA certificate"));
	}

	auto& configuration = VeyonCore::config();
	// keep configured CA certificates which already contain this CA (e.g. during a rotation)
	const auto configured = Veyon::Crypto::Certificate::chainFromPem(configuration.tlsCaCertificate().toUtf8());
	if (configured.has_value() == false || configured->contains(*caCertificate) == false)
	{
		configuration.setTlsCaCertificate(QString::fromUtf8(caCertificate->toPem()));
	}
	configuration.setTlsEnrollmentUrl(url);

	QString errorString;
	return write(m_configurationWriter(errorString), errorString);
}



PkiAuthorityOperations::Result PkiAuthorityOperations::saveConfiguration()
{
	QString errorString;
	return write(m_configurationWriter(errorString), errorString);
}



PkiAuthorityOperations::Result PkiAuthorityOperations::issueLocalCertificate(VeyonConfiguration& configuration)
{
	PkiLocalAuthority localAuthority(m_clock);
	PkiEnrollmentHttpTransport transport;

	PkiEnrollmentClient::Dependencies dependencies;
	dependencies.transport = &transport;
	dependencies.localAuthority = &localAuthority;
	if (m_clock)
	{
		dependencies.clock = m_clock;
	}

	PkiEnrollmentClient client(dependencies);
	client.step(configuration, true);
	if (client.wasBusy())
	{
		return fail(Status::Failed, tr("The certificate of this computer is being requested by another process "
									   "(Veyon Service); it will be installed shortly."));
	}

	const auto& state = client.state();
	if (state.phase == PkiEnrollmentClientState::Phase::Enrolled)
	{
		return {};
	}
	if (state.phase == PkiEnrollmentClientState::Phase::Inactive)
	{
		return fail(Status::Failed, tr("This computer doesn't request a certificate: TLS is disabled for incoming "
									   "connections (TLS/ServerMode)."));
	}

	return fail(Status::Failed, tr("The certificate of this computer could not be issued: %1").arg(state.lastError.isEmpty() ? PkiEnrollmentClientState::resultName(state.lastResult) : TlsPinCollector::printable(state.lastError)));
}



PkiAuthorityOperations::Result PkiAuthorityOperations::exportVerifiedBackup(const QString& fileName, Veyon::Crypto::ByteView passphrase,
																			bool includeIssueLog, SecretExport::Kdf kdf)
{
	const auto backup = m_authority.exportCaBackup(passphrase, includeIssueLog, kdf);
	if (backup.has_value() == false)
	{
		return authorityError(tr("Could not create the backup"));
	}

	QString errorString;
	if (SecretInputOutput::writeFile(fileName, QJsonDocument(*backup).toJson(), true, &errorString) == false)
	{
		return fail(Status::Failed, tr("Could not write %1: %2").arg(fileName, errorString));
	}

	const auto written = readJsonObjectFile(fileName, MaximumBackupFileSize, &errorString);
	if (written.has_value() == false)
	{
		return fail(Status::Failed, tr("The backup %1 could not be verified: %2").arg(fileName, errorString));
	}
	if (m_authority.verifyCaBackup(*written, passphrase) == false)
	{
		return authorityError(tr("The backup %1 could not be verified").arg(fileName));
	}

	return {};
}



PkiAuthorityOperations::WriteResult PkiAuthorityOperations::writeSystemConfiguration(QString& errorString)
{
	if (isSystemConfigurationWritable() == false)
	{
		errorString = tr("Writing the configuration requires administrator privileges.");
		return WriteResult::InsufficientPrivileges;
	}

	// applied like `veyon-cli config set`: e.g. the firewall exception of the enrollment server
	ConfigurationManager configurationManager;
	if (configurationManager.saveConfiguration() == false)
	{
		errorString = configurationManager.errorString();
		return WriteResult::Failed;
	}
	if (configurationManager.applyConfiguration() == false)
	{
		errorString = configurationManager.errorString();
		return WriteResult::SavedNotApplied;
	}

	return WriteResult::Written;
}



std::optional<QStringList> PkiAuthorityOperations::readRevokedSerialsFromSystemConfiguration()
{
	Configuration::LocalStore store(Configuration::Store::Scope::System);
	VeyonConfiguration storedConfiguration(&store);
	storedConfiguration.reloadFromStore();
	return storedConfiguration.tlsRevokedSerials();
}



PkiAuthorityOperations::WriteResult PkiAuthorityOperations::writeRevokedSerialsToSystemConfiguration(const QStringList& serials,
																									 QString& errorString)
{
	Configuration::LocalStore store(Configuration::Store::Scope::System);
	if (store.isWritable() == false)
	{
		errorString = tr("Writing the configuration requires administrator privileges.");
		return WriteResult::InsufficientPrivileges;
	}

	// the stored configuration with this one key changed: pending changes of other configurator
	// pages are not saved along
	VeyonConfiguration storedConfiguration(&store);
	storedConfiguration.reloadFromStore();
	storedConfiguration.setTlsRevokedSerials(serials);
	store.flush(&storedConfiguration);

	// LocalStore::flush() reports no errors, and settings objects of one file share a cache in this
	// process: write the cache once more and check its status
	const std::unique_ptr<QSettings> settings(store.createSettingsObject());
	settings->sync();
	const auto stored = readRevokedSerialsFromSystemConfiguration();
	if (settings->status() != QSettings::NoError || stored.has_value() == false || *stored != serials)
	{
		errorString = tr("The revoked certificates could not be saved in the configuration.");
		return WriteResult::Failed;
	}

	return WriteResult::Written;
}



std::optional<QJsonObject> PkiAuthorityOperations::readJsonObjectFile(const QString& fileName, qsizetype maximumSize, QString* error)
{
	QFile file(fileName);
	if (file.open(QFile::ReadOnly) == false)
	{
		*error = file.errorString();
		return std::nullopt;
	}

	auto data = file.read(maximumSize + 1);
	if (data.size() > maximumSize)
	{
		data.fill(0);
		*error = tr("The file is too large.");
		return std::nullopt;
	}

	QJsonParseError parseError{};
	const auto document = QJsonDocument::fromJson(data, &parseError);
	data.fill(0);
	if (parseError.error != QJsonParseError::NoError || document.isObject() == false)
	{
		*error = tr("The file is not a valid JSON document.");
		return std::nullopt;
	}

	return document.object();
}



PkiAuthorityOperations::Result PkiAuthorityOperations::fail(Status status, const QString& error) const
{
	return {status, error};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::authorityError(const QString& action) const
{
	// PkiAuthority errors are English texts without untrusted content
	return {Status::Failed, QStringLiteral("%1: %2").arg(action, m_authority.lastError())};
}



PkiAuthorityOperations::Result PkiAuthorityOperations::write(WriteResult writeResult, const QString& errorString) const
{
	switch (writeResult)
	{
	case WriteResult::Written: return {};
	case WriteResult::InsufficientPrivileges: return {Status::InsufficientPrivileges, errorString};
	case WriteResult::SavedNotApplied: return {Status::Failed, errorString, true};
	case WriteResult::Failed: break;
	}

	return {Status::Failed, errorString};
}



QString PkiAuthorityOperations::csvField(QString value)
{
	// formula injection (OWASP): =, +, -, @, tab and carriage return start a formula in spreadsheets
	static const QString formulaStarts = QStringLiteral("=+-@\t\r");
	// ("-" alone, the placeholder of an empty date, is no formula)
	if (value.isEmpty() == false && formulaStarts.contains(value.at(0)) && value != QLatin1String("-"))
	{
		value.prepend(QLatin1Char('\''));
	}
	return QStringLiteral("\"%1\"").arg(value.replace(QLatin1Char('"'), QStringLiteral("\"\"")));
}



QString PkiAuthorityOperations::csvLine(const QStringList& fields)
{
	QStringList quoted;
	quoted.reserve(fields.size());
	for (const auto& field : fields)
	{
		quoted.append(csvField(field));
	}
	return quoted.join(QLatin1Char(','));
}



PkiAuthorityOperations::Result PkiAuthorityOperations::writeTrustBundle(const QString& fileName, bool withModes)
{
	Result result;
	const auto bundle = createTrustBundle(withModes, &result);
	if (bundle.has_value() == false)
	{
		return result;
	}

	const auto json = bundle->toJson();
	if (json.has_value() == false)
	{
		return fail(Status::Failed, tr("The trust bundle is not valid."));
	}

	QString errorString;
	if (SecretInputOutput::writeFile(fileName, *json, true, &errorString) == false)
	{
		return fail(Status::Failed, tr("Could not write %1: %2").arg(fileName, errorString));
	}

	return {};
}
