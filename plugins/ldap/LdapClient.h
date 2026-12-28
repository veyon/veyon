// SPDX-FileCopyrightText: 2019-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: LGPL-2.0-or-later

#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QUrl>

#include "LdapCommon.h"

#include <functional>

namespace KLDAPCore {
class LdapConnection;
class LdapObject;
class LdapOperation;
class LdapServer;
}

class LdapConfiguration;

class LdapClient : public QObject
{
	Q_OBJECT
public:
	enum class Scope {
		Base,
		One,
		Sub
	};
	Q_ENUM(Scope)

	enum ConnectionSecurity {
		ConnectionSecurityNone,
		ConnectionSecurityTLS,
		ConnectionSecuritySSL,
		ConnectionSecurityCount,
	};
	Q_ENUM(ConnectionSecurity)

	enum TLSVerifyMode {
		TLSVerifyDefault,
		TLSVerifyNever,
		TLSVerifyCustomCert,
		TLSVerifyModeCount
	};
	Q_ENUM(TLSVerifyMode)

	using Objects = QMap<QString, QMap<QString, QStringList>>;

	explicit LdapClient(const LdapConfiguration& configuration, const QUrl& url = QUrl(), QObject* parent = nullptr);
	~LdapClient() override;

	const LdapConfiguration& configuration() const
	{
		return m_configuration;
	}

	bool isConnected() const
	{
		return m_state >= Connected;
	}

	bool isBound() const
	{
		return m_state >= Bound;
	}

	QString errorString() const;
	QString errorDescription() const;

	// whether any query since resetQueryStatus() failed: not connected, connection lost (also
	// after the retry), timed out, aborted (cancelled broker request) or completed with a result
	// code other than LDAP_SUCCESS (e.g. size limit exceeded, busy, insufficient access, no such
	// object); results of such queries must not be used for access control decisions
	void resetQueryStatus()
	{
		m_queryFailed = false;
	}

	bool hasQueryFailed() const
	{
		return m_queryFailed;
	}

	// tests
	void setBindCredentialsRetryInterval(int interval)
	{
		m_bindCredentialsRetryInterval = interval;
	}

	Objects queryObjects(const QString& dn, const QStringList& attributes, const QString& filter, Scope scope);

	QStringList queryAttributeValues(const QString& dn, const QString& attribute,
									 const QString& filter = QStringLiteral("(objectclass=*)"),
									 Scope scope = Scope::Base);

	QStringList queryDistinguishedNames(const QString& dn, const QString& filter, Scope scope);

	QStringList queryObjectAttributes(const QString& dn);

	QStringList queryBaseDn();

	QStringList queryNamingContexts(const QString& attribute = {});

	QString baseDn();

	static QString parentDn(const QString& dn);
	static QString stripBaseDn(const QString& dn, const QString& baseDn);
	static QString addBaseDn(const QString& rdns, const QString& baseDn);

	static QStringList stripBaseDn(const QStringList& dns, const QString& baseDn);

	static QString constructSubDn(const QString& subtree, const QString& baseDn);

	static QString constructQueryFilter(const QString& filterAttribute,
										const QString& filterValue,
										const QString& extraFilter = {});

	static QString escapeFilterValue(const QString& filterValue);

	static QStringList toRDNs(const QString& dn);

	static QString cn()
	{
		return QStringLiteral("cn");
	}

	static constexpr int DefaultQueryTimeout = 3000;

	static constexpr int DefaultBindCredentialsRetryInterval = 30000;

private:
	static constexpr auto LdapLibraryDebugAny = -1;
	static constexpr int AbortCheckInterval = 250;
	static constexpr int MaximumSearchDuration = 30000;
	static constexpr int PageSize = 500;
	static constexpr int KeepAliveIdle = 60;
	static constexpr int KeepAliveProbes = 3;
	static constexpr int KeepAliveInterval = 10;

	enum class SearchResult {
		Success,
		ConnectionError,
		ResultError,
		Timeout,
		Aborted,
	};

	using EntryHandler = std::function<void(const KLDAPCore::LdapObject&)>;

	bool search(const QString& dn, Scope scope, const QString& filter, const QStringList& attributes,
				const EntryHandler& handleEntry);
	SearchResult runSearch(const QString& dn, Scope scope, const QString& filter, const QStringList& attributes,
						   QList<KLDAPCore::LdapObject>& entries);
	SearchResult receiveSearchResults(int id, const QElapsedTimer& searchTimer, QList<KLDAPCore::LdapObject>& entries);

	bool loadBindPassword();
	bool reconnect();
	bool connectAndBind(const QUrl& url);
	void initTLS();
	void logDefaultCertificateVerificationHint() const;

	const LdapConfiguration& m_configuration;
	KLDAPCore::LdapServer* m_server;
	KLDAPCore::LdapConnection* m_connection;
	KLDAPCore::LdapOperation* m_operation;

	enum State {
		Disconnected,
		Connected,
		Bound,
		StateCount
	};

	State m_state = Disconnected;
	bool m_bindCredentialsUnavailable = false;
	QElapsedTimer m_bindCredentialsRetryTimer;
	int m_bindCredentialsRetryInterval = DefaultBindCredentialsRetryInterval;

	bool m_queryFailed = false;

	QString m_baseDn;
	QString m_namingContextAttribute;

	const int m_queryTimeout{DefaultQueryTimeout};
};
