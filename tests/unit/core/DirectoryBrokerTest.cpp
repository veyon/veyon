// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QBuffer>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QSet>
#include <QtTest>

#include "DirectoryBrokerClient.h"
#include "DirectoryBrokerFeaturePlugin.h"
#include "DirectoryBrokerLimits.h"
#include "DirectoryBrokerMessage.h"
#include "DirectoryBrokerPendingRequests.h"
#include "DirectoryBrokerRequestQueue.h"
#include "DirectoryBrokerService.h"
#include "DummyDirectoryPlugin.h"
#include "FeatureMessage.h"
#include "ObjectDirectoryManager.h"
#include "RemoteObjectDirectory.h"
#include "RemoteUserGroupsBackend.h"
#include "ServiceDataManager.h"
#include "VeyonServerInterface.h"
#include "VncServerClient.h"

#include <cstdlib>
#include <functional>
#include <memory>

using namespace DirectoryBrokerProtocol;
using Request = DirectoryBrokerMessage::Request;
using Reply = DirectoryBrokerMessage::Reply;


// broker client for the remote classes: either answered by a DirectoryBrokerService in this process
// (same code path as over IPC) or permanently unavailable
class TestBrokerClient : public QObject, public DirectoryBrokerClient
{
public:
	explicit TestBrokerClient(DirectoryBrokerService* service) :
		m_service(service)
	{
	}

	Reply request(const QString& command, const QVariantMap& arguments) override
	{
		++requestCount;

		std::optional<Reply> reply;
		requestAsync(command, arguments, [&reply](const Reply& result) { reply = result; });
		(void)QTest::qWaitFor([&reply]() { return reply.has_value(); }, DirectoryBrokerLimits::RequestTimeout);

		return reply.value_or(DirectoryBrokerMessage::error(0, Error::Timeout));
	}

	void requestAsync(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler, Priority priority) override
	{
		if (requestSent)
		{
			requestSent(command, priority);
		}
		requestAsync(command, arguments, handler);
	}

	void requestAsync(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler) override
	{
		const auto requestId = m_nextRequestId++;
		++sentRequestCount;

		const auto interceptedReply = intercept ? intercept(command) : std::nullopt;
		if (interceptedReply.has_value())
		{
			QMetaObject::invokeMethod(this, [handler, interceptedReply]() { handler(*interceptedReply); }, Qt::QueuedConnection);
			return;
		}

		if (m_service == nullptr || available == false)
		{
			QMetaObject::invokeMethod(this, [handler, requestId]() {
				handler(DirectoryBrokerMessage::error(requestId, Error::Unavailable, QStringLiteral("broker down")));
			}, Qt::QueuedConnection);
			return;
		}

		// encode and decode as over IPC
		const auto ipcRequest = IpcMessage::decodeRequest(
			IpcMessage::encodeRequest(DirectoryBrokerMessage::toIpcRequest(int(requestId), command, arguments)));
		m_service->handleRequest(QStringLiteral("test"), DirectoryBrokerMessage::fromIpcRequest(*ipcRequest),
								 [handler, requestId, command](const Reply& reply) {
			const auto response = IpcMessage::decodeResponse(IpcMessage::encodeResponse(DirectoryBrokerMessage::toIpcResponse(int(requestId), reply)));
			handler(DirectoryBrokerMessage::fromIpcResponse(requestId, command, *response));
		});
	}

	void setService(DirectoryBrokerService* service)
	{
		m_service = service;
	}

	bool available = true;
	// answers requests instead of the service
	std::function<std::optional<Reply>(const QString& command)> intercept;
	// asynchronous requests with their priority
	std::function<void(const QString& command, Priority priority)> requestSent;
	// synchronous requests
	int requestCount = 0;
	// all requests sent, asynchronous ones included
	int sentRequestCount = 0;

private:
	DirectoryBrokerService* m_service;
	quint32 m_nextRequestId = 1;
};



class TestServer : public VeyonServerInterface
{
public:
	TestServer() :
		VeyonServerInterface(nullptr)
	{
	}

	FeatureWorkerManager& featureWorkerManager() override
	{
		std::abort();
	}

	bool sendFeatureMessageReply(const MessageContext& context, const FeatureMessage& reply) override
	{
		Q_UNUSED(context)
		// as received by the master
		FeatureMessage receivedReply;
		if (receivedReply.fromByteArray(reply.toByteArray()) == false)
		{
			return false;
		}
		const auto decodedReply = DirectoryBrokerMessage::replyFromFeatureMessage(receivedReply);
		if (decodedReply.has_value())
		{
			replies.append(*decodedReply);
			if (replyHandler)
			{
				replyHandler(*decodedReply);
			}
		}
		return true;
	}

	const VncServerClient* vncServerClient(const MessageContext& context) const override
	{
		Q_UNUSED(context)
		return &client;
	}

	int vncServerBasePort() const override
	{
		return 0;
	}

	QString vncServerLocalSocketPath() const override
	{
		return {};
	}

	void setMinimumFramebufferUpdateInterval(const MessageContext& context, int interval) override
	{
		Q_UNUSED(context)
		Q_UNUSED(interval)
	}

	VncServerClient client;
	QList<Reply> replies;
	std::function<void(const Reply&)> replyHandler;
};



// broker client of a master: asynchronous requests are sent through a DirectoryBrokerRequestQueue as
// feature messages to a DirectoryBrokerFeaturePlugin, i.e. checked against the limits of a session server
class QueuedBrokerClient : public QObject, public DirectoryBrokerClient
{
public:
	QueuedBrokerClient(DirectoryBrokerFeaturePlugin& plugin, TestServer& server) :
		m_queue(m_pendingRequests, [this, &plugin, &server](const Request& request) {
			++sentRequestCount;
			sentCommands.append(request.command);
			// as over the network: not before the queue has returned
			QMetaObject::invokeMethod(this, [this, request, &plugin, &server]() {
				FeatureMessage message{DirectoryBrokerMessage::featureUid()};
				DirectoryBrokerMessage::toFeatureMessage(request, message);
				plugin.handleFeatureMessage(server, MessageContext(&m_device, &m_connection), message);
			}, Qt::QueuedConnection);
		}, QStringLiteral("no reply"))
	{
		m_device.open(QBuffer::ReadWrite);
		server.replyHandler = [this](const Reply& reply) {
			rateLimitedReplyCount += reply.errorCode() == QString(Error::RateLimited) ? 1 : 0;
			ReplyHandler handler;
			if (m_pendingRequests.complete(reply, handler) && handler)
			{
				QMetaObject::invokeMethod(this, [handler, reply]() { handler(reply); }, Qt::QueuedConnection);
			}
		};
	}

	Reply request(const QString& command, const QVariantMap& arguments) override
	{
		std::optional<Reply> reply;
		requestAsync(command, arguments, [&reply](const Reply& result) { reply = result; });
		(void)QTest::qWaitFor([&reply]() { return reply.has_value(); }, 2 * DirectoryBrokerLimits::RequestTimeout);

		return reply.value_or(DirectoryBrokerMessage::error(0, Error::Timeout));
	}

	void requestAsync(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler) override
	{
		m_queue.enqueue(command, arguments, handler);
	}

	void requestAsync(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler, Priority priority) override
	{
		m_queue.enqueue(command, arguments, handler, priority);
	}

	void raisePriority(const QString& command, const QVariantMap& arguments, Priority priority) override
	{
		m_queue.raisePriority(command, arguments, priority);
	}

	DirectoryBrokerRequestQueue& queue()
	{
		return m_queue;
	}

	int sentRequestCount = 0;
	QStringList sentCommands;
	int rateLimitedReplyCount = 0;

private:
	QBuffer m_device;
	QObject m_connection;
	DirectoryBrokerPendingRequests m_pendingRequests;
	DirectoryBrokerRequestQueue m_queue;
};



// directory which answers queries from its objects, like the builtin directory
class LoopbackHostDirectory : public ObjectDirectory
{
public:
	LoopbackHostDirectory() :
		ObjectDirectory(nullptr)
	{
	}

	void update() override
	{
		const DirectoryObject location(DirectoryObject::Type::Location, QStringLiteral("Room"));
		addOrUpdateObject(location, rootObject());
		addOrUpdateObject(DirectoryObject(DirectoryObject::Type::Host, QStringLiteral("loopback"), QStringLiteral("127.0.0.1")), location);
		addOrUpdateObject(DirectoryObject(DirectoryObject::Type::Host, QStringLiteral("pc1"), QStringLiteral("pc1.example.org")), location);
		addOrUpdateObject(DirectoryObject(DirectoryObject::Type::Host, QStringLiteral("pc2"), QStringLiteral("pc2")), location);
	}
};



// Directory and user-groups broker (docs/specs/04-directory-broker.md §7)
class DirectoryBrokerTest : public QObject
{
	Q_OBJECT
private:
	qint64 m_now = 1000;

	std::unique_ptr<DirectoryBrokerService> createService(DummyDirectoryPlugin& plugin, DummyObjectDirectory** directory = nullptr)
	{
		return std::make_unique<DirectoryBrokerService>(
			[&plugin, directory]() {
			auto createdDirectory = plugin.createObjectDirectory(nullptr);
			if (directory)
			{
				*directory = static_cast<DummyObjectDirectory*>(createdDirectory);
			}
			return createdDirectory;
		},
			[&plugin]() { return &plugin; },
			[this]() { return m_now; });
	}

	static Reply call(DirectoryBrokerService& service, const QString& command, const QVariantMap& arguments = {},
					  const QString& clientId = QStringLiteral("session1"))
	{
		static quint32 requestId = 0;
		std::optional<Reply> reply;
		int calls = 0;
		QElapsedTimer timer;
		timer.start();
		service.handleRequest(clientId, {++requestId, command, arguments}, [&reply, &calls](const Reply& result) {
			reply = result;
			++calls;
		});
		(void)QTest::qWaitFor([&reply]() { return reply.has_value(); }, 5000);
		s_lastCallDuration = timer.elapsed();
		// exactly once
		QTest::qWait(1);
		if (calls != 1)
		{
			return DirectoryBrokerMessage::error(0, QLatin1String("handler-called-more-than-once"));
		}
		return reply.value_or(DirectoryBrokerMessage::error(0, QLatin1String("no-reply")));
	}

	// error code, message and duration of a reply for failure messages
	static QByteArray describe(const Reply& reply)
	{
		return QStringLiteral("error \"%1\" (%2) after %3 ms")
			.arg(reply.errorCode(), reply.errorMessage())
			.arg(s_lastCallDuration)
			.toUtf8();
	}

	static inline qint64 s_lastCallDuration = 0;

	static int jsonSize(const Reply& reply)
	{
		return int(IpcMessage::encodeResponse(DirectoryBrokerMessage::toIpcResponse(1, reply)).size());
	}

	static Request request(const QString& command, const QVariantMap& arguments)
	{
		return {1, command, arguments};
	}

	static QString longString(int bytes)
	{
		return QString(bytes, QLatin1Char('x'));
	}

private Q_SLOTS:
	void init()
	{
		m_now = 1000;
	}

	void featureMessageEncoding()
	{
		const Request request{42, QString(Command::DirectoryQueryObjects), {{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("HostAddress")}, {Key::Value, QStringLiteral("pc1.example.org")}}};

		FeatureMessage message{DirectoryBrokerMessage::featureUid()};
		DirectoryBrokerMessage::toFeatureMessage(request, message);

		FeatureMessage received;
		QVERIFY(received.fromByteArray(message.toByteArray()));
		const auto decoded = DirectoryBrokerMessage::requestFromFeatureMessage(received);
		QVERIFY(decoded.has_value());
		QCOMPARE(decoded->requestId, 42u);
		QCOMPARE(decoded->command, request.command);
		QCOMPARE(decoded->arguments, request.arguments);
		QVERIFY(DirectoryBrokerMessage::validateRequest(*decoded).has_value() == false);

		// other features and malformed envelopes are not broker messages
		FeatureMessage otherFeature{Feature::Uid::createUuid()};
		DirectoryBrokerMessage::toFeatureMessage(request, otherFeature);
		QVERIFY(DirectoryBrokerMessage::requestFromFeatureMessage(otherFeature).has_value() == false);

		FeatureMessage numericRequestId{DirectoryBrokerMessage::featureUid()};
		numericRequestId.addArgument(DirectoryBrokerMessage::Argument::RequestId, QStringLiteral("42"))
			.addArgument(DirectoryBrokerMessage::Argument::Command, request.command)
			.addArgument(DirectoryBrokerMessage::Argument::Arguments, request.arguments);
		QVERIFY(DirectoryBrokerMessage::requestFromFeatureMessage(numericRequestId).has_value() == false);

		// oversized and too deeply nested arguments are not even parsed
		const auto rawRequest = [&request](const QByteArray& arguments) {
			FeatureMessage rawMessage{DirectoryBrokerMessage::featureUid()};
			rawMessage.addArgument(DirectoryBrokerMessage::Argument::RequestId, qint64(1))
				.addArgument(DirectoryBrokerMessage::Argument::Command, request.command)
				.addArgument(DirectoryBrokerMessage::Argument::Arguments, arguments);
			return DirectoryBrokerMessage::requestFromFeatureMessage(rawMessage);
		};
		QVERIFY(rawRequest(QByteArrayLiteral("{}")).has_value());
		QVERIFY(rawRequest(QByteArray("{\"Value\":\"") + QByteArray(DirectoryBrokerLimits::MaximumRequestSize, 'x') + QByteArray("\"}")).has_value() == false);
		QVERIFY(rawRequest(QByteArray("{\"a\":") + QByteArray(20, '[') + QByteArray(20, ']') + QByteArray("}")).has_value() == false);
		QVERIFY(rawRequest(QByteArrayLiteral("[]")).has_value() == false);
		QVERIFY(rawRequest(QByteArrayLiteral("{")).has_value() == false);

		// replies echo the RequestId
		FeatureMessage replyMessage{DirectoryBrokerMessage::featureUid()};
		DirectoryBrokerMessage::toFeatureMessage(DirectoryBrokerMessage::error(42, Error::Denied, QStringLiteral("no")), replyMessage);
		const auto reply = DirectoryBrokerMessage::replyFromFeatureMessage(replyMessage);
		QVERIFY(reply.has_value());
		QCOMPARE(reply->requestId, 42u);
		QVERIFY(reply->isError());
		QCOMPARE(reply->errorCode(), QString(Error::Denied));
	}

	void ipcEncoding()
	{
		const auto object = DummyObjectDirectory::host(1, 2);
		const Reply reply{7, QString(Command::DirectoryQueryObjects), {{Key::Objects, QVariantList{DirectoryBrokerMessage::objectToVariant(object)}}, {Key::NextCursor, QString()}}};

		const auto response = IpcMessage::decodeResponse(IpcMessage::encodeResponse(DirectoryBrokerMessage::toIpcResponse(7, reply)));
		QVERIFY(response.has_value());
		const auto decoded = DirectoryBrokerMessage::fromIpcResponse(7, reply.command, *response);
		QVERIFY(decoded.isError() == false);

		const auto objects = decoded.arguments.value(Key::Objects).toList();
		QCOMPARE(objects.size(), 1);
		const auto decodedObject = DirectoryBrokerMessage::objectFromVariant(objects.first());
		QVERIFY(decodedObject.has_value());
		QVERIFY(decodedObject->exactMatch(object));
		QCOMPARE(decodedObject->macAddress(), object.macAddress());

		// broker errors are passed on, other and missing error codes become "unavailable"
		const auto denied = DirectoryBrokerMessage::fromIpcResponse(1, reply.command, {1, false, QStringLiteral("denied"), {}});
		QCOMPARE(denied.errorCode(), QString(Error::Denied));
		const auto unknown = DirectoryBrokerMessage::fromIpcResponse(1, reply.command, {1, false, QStringLiteral("unknown-command"), {}});
		QCOMPARE(unknown.errorCode(), QString(Error::Unavailable));
		const auto failed = DirectoryBrokerMessage::fromIpcResponse(1, reply.command, {});
		QCOMPARE(failed.errorCode(), QString(Error::Unavailable));
	}

	// the TLS name binding attributes (05-tls.md §5.1, §5.7) pass the broker
	void ipcEncodingOfNameBinding()
	{
		auto withDnsName = DummyObjectDirectory::host(1, 2);
		withDnsName.setDnsHostName(QStringLiteral("pc02.school.example"));
		auto scanned = DummyObjectDirectory::host(1, 3);
		scanned.setAddressAuthoritative(false);
		// all keys at once (never produced by a directory: scanned objects have no DNS name)
		auto allKeys = withDnsName;
		allKeys.setAddressAuthoritative(false);
		QCOMPARE(DirectoryBrokerMessage::objectToVariant(withDnsName).toMap().size(), 8);
		QCOMPARE(DirectoryBrokerMessage::objectToVariant(allKeys).toMap().size(), 9);

		for (const auto& object : {withDnsName, scanned, allKeys})
		{
			const Reply reply{7, QString(Command::DirectoryQueryObjects), {{Key::Objects, QVariantList{DirectoryBrokerMessage::objectToVariant(object)}}, {Key::NextCursor, QString()}}};
			const auto response =
				IpcMessage::decodeResponse(IpcMessage::encodeResponse(DirectoryBrokerMessage::toIpcResponse(7, reply)));
			QVERIFY(response.has_value());
			const auto decoded = DirectoryBrokerMessage::fromIpcResponse(7, reply.command, *response);
			QVERIFY(decoded.isError() == false);
			const auto objects = decoded.arguments.value(Key::Objects).toList();
			QCOMPARE(objects.size(), 1);
			const auto decodedObject = DirectoryBrokerMessage::objectFromVariant(objects.first());
			QVERIFY(decodedObject.has_value());
			QVERIFY(decodedObject->exactMatch(object));
			QCOMPARE(decodedObject->dnsHostName(), object.dnsHostName());
			QCOMPARE(decodedObject->isAddressAuthoritative(), object.isAddressAuthoritative());
		}

		auto map = DirectoryBrokerMessage::objectToVariant(allKeys).toMap();
		auto stringFlag = map;
		stringFlag[QStringLiteral("AddressIsAuthoritative")] = QStringLiteral("false");
		QVERIFY(DirectoryBrokerMessage::objectFromVariant(stringFlag).has_value() == false);
		auto nonStringName = map;
		nonStringName[QStringLiteral("DnsHostName")] = true;
		QVERIFY(DirectoryBrokerMessage::objectFromVariant(nonStringName).has_value() == false);
		auto tooManyKeys = map;
		tooManyKeys[QStringLiteral("Extra")] = QStringLiteral("x");
		QVERIFY(DirectoryBrokerMessage::objectFromVariant(tooManyKeys).has_value() == false);
	}

	void replyObjectValidation()
	{
		auto map = DirectoryBrokerMessage::objectToVariant(DummyObjectDirectory::host(0, 0)).toMap();
		QVERIFY(DirectoryBrokerMessage::objectFromVariant(map).has_value());

		auto rootType = map;
		rootType[QStringLiteral("Type")] = int(DirectoryObject::Type::Root);
		QVERIFY(DirectoryBrokerMessage::objectFromVariant(rootType).has_value() == false);

		auto badType = map;
		badType[QStringLiteral("Type")] = 3.5;
		QVERIFY(DirectoryBrokerMessage::objectFromVariant(badType).has_value() == false);
		badType[QStringLiteral("Type")] = QStringLiteral("3");
		QVERIFY(DirectoryBrokerMessage::objectFromVariant(badType).has_value() == false);
		badType[QStringLiteral("Type")] = 1e300;
		QVERIFY(DirectoryBrokerMessage::objectFromVariant(badType).has_value() == false);

		auto noUid = map;
		noUid.remove(QStringLiteral("Uid"));
		QVERIFY(DirectoryBrokerMessage::objectFromVariant(noUid).has_value() == false);

		auto hugeName = map;
		hugeName[QStringLiteral("Name")] = longString(DirectoryBrokerLimits::MaximumReplyStringSize + 1);
		QVERIFY(DirectoryBrokerMessage::objectFromVariant(hugeName).has_value() == false);

		auto nested = map;
		nested[QStringLiteral("Name")] = QVariantMap{{QStringLiteral("a"), 1}};
		QVERIFY(DirectoryBrokerMessage::objectFromVariant(nested).has_value() == false);
	}

	void requestValidation_data()
	{
		QTest::addColumn<QString>("command");
		QTest::addColumn<QVariantMap>("arguments");
		QTest::addColumn<QString>("error");

		const auto uid = DummyObjectDirectory::location(0).uid().toString();

		QTest::newRow("valid update") << QString(Command::DirectoryUpdate) << QVariantMap{} << QString();
		QTest::newRow("valid query") << QString(Command::DirectoryQueryObjects)
									 << QVariantMap{{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}} << QString();
		QTest::newRow("valid groups") << QString(Command::UserGroupsGroupsOfUser)
									  << QVariantMap{{Key::Username, QStringLiteral("teacher")}, {Key::QueryDomainGroups, true}} << QString();
		QTest::newRow("unknown command") << QStringLiteral("Directory.Delete") << QVariantMap{} << QString(Error::BadRequest);
		QTest::newRow("error as command") << QString(Command::Error) << QVariantMap{} << QString(Error::BadRequest);
		QTest::newRow("unknown type name") << QString(Command::DirectoryQueryObjects)
										   << QVariantMap{{Key::Type, QStringLiteral("Computer")}, {Key::Attribute, QStringLiteral("None")}}
										   << QString(Error::BadRequest);
		QTest::newRow("numeric type") << QString(Command::DirectoryQueryObjects)
									  << QVariantMap{{Key::Type, 3}, {Key::Attribute, QStringLiteral("None")}} << QString(Error::BadRequest);
		QTest::newRow("numeric type string") << QString(Command::DirectoryQueryObjects)
											 << QVariantMap{{Key::Type, QStringLiteral("3")}, {Key::Attribute, QStringLiteral("None")}}
											 << QString(Error::BadRequest);
		QTest::newRow("lower case attribute") << QString(Command::DirectoryQueryObjectAttribute)
											  << QVariantMap{{Key::ObjectUid, uid}, {Key::Attribute, QStringLiteral("macaddress")}}
											  << QString(Error::BadRequest);
		QTest::newRow("missing argument") << QString(Command::DirectoryQueryParents) << QVariantMap{} << QString(Error::BadRequest);
		QTest::newRow("unknown argument") << QString(Command::DirectoryUpdate) << QVariantMap{{QStringLiteral("Filter"), QStringLiteral("(cn=*)")}}
										  << QString(Error::BadRequest);
		QTest::newRow("invalid uid") << QString(Command::DirectoryQueryParents) << QVariantMap{{Key::ObjectUid, QStringLiteral("cn=admin")}}
									 << QString(Error::BadRequest);
		QTest::newRow("invalid cursor") << QString(Command::DirectoryUpdate) << QVariantMap{{Key::Cursor, QStringLiteral("../../etc")}}
										<< QString(Error::BadRequest);
		QTest::newRow("upper case cursor") << QString(Command::DirectoryUpdate) << QVariantMap{{Key::Cursor, QString(32, QLatin1Char('A'))}}
										   << QString(Error::BadRequest);
		QTest::newRow("bool as string") << QString(Command::UserGroupsList) << QVariantMap{{Key::QueryDomainGroups, QStringLiteral("true")}}
										<< QString(Error::BadRequest);
		QTest::newRow("empty user name") << QString(Command::UserGroupsGroupsOfUser) << QVariantMap{{Key::Username, QString()}}
										 << QString(Error::BadRequest);
		QTest::newRow("user name 256 bytes") << QString(Command::UserGroupsGroupsOfUser) << QVariantMap{{Key::Username, longString(256)}} << QString();
		QTest::newRow("user name 257 bytes") << QString(Command::UserGroupsGroupsOfUser) << QVariantMap{{Key::Username, longString(257)}}
											 << QString(Error::BadRequest);
		QTest::newRow("multi-byte user name over 256 bytes") << QString(Command::UserGroupsGroupsOfUser)
															 << QVariantMap{{Key::Username, QString(129, QChar(0x00e4))}} << QString(Error::BadRequest);
		QTest::newRow("control character") << QString(Command::UserGroupsGroupsOfUser)
										   << QVariantMap{{Key::Username, QStringLiteral("a\nb")}} << QString(Error::BadRequest);
		QTest::newRow("NUL character") << QString(Command::DirectoryQueryObjects)
									   << QVariantMap{{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("Name")}, {Key::Value, QString(QString(QChar(0)) + QStringLiteral("*"))}}
									   << QString(Error::BadRequest);
		QTest::newRow("lone surrogate") << QString(Command::UserGroupsGroupSecurityIdentifier)
										<< QVariantMap{{Key::GroupName, QString(QChar(0xd800))}} << QString(Error::BadRequest);
		QTest::newRow("too many arguments") << QString(Command::DirectoryUpdate)
											<< QVariantMap{{QStringLiteral("a"), 1}, {QStringLiteral("b"), 1}, {QStringLiteral("c"), 1}, {QStringLiteral("d"), 1}, {QStringLiteral("e"), 1}, {QStringLiteral("f"), 1}, {QStringLiteral("g"), 1}, {QStringLiteral("h"), 1}, {QStringLiteral("i"), 1}}
											<< QString(Error::TooLarge);
	}

	void requestValidation()
	{
		QFETCH(QString, command);
		QFETCH(QVariantMap, arguments);
		QFETCH(QString, error);

		const auto result = DirectoryBrokerMessage::validateRequest(request(command, arguments));
		if (error.isEmpty())
		{
			QVERIFY(result.has_value() == false);
		}
		else
		{
			QVERIFY(result.has_value());
			QCOMPARE(result->errorCode(), error);
			QCOMPARE(result->requestId, 1u);
		}
	}

	void pendingRequests()
	{
		DirectoryBrokerPendingRequests pendingRequests;

		const auto first = pendingRequests.add(QString(Command::UserGroupsList));
		const auto second = pendingRequests.add(QString(Command::UserGroupsList));
		QVERIFY(second > first);

		DirectoryBrokerPendingRequests::ReplyHandler handler;

		// unknown RequestId
		QVERIFY(pendingRequests.complete({second + 100, QString(Command::UserGroupsList), {}}, handler) == false);
		// reply to a different command
		QVERIFY(pendingRequests.complete({first, QString(Command::UserGroupsGroupsOfUser), {}}, handler) == false);

		QVERIFY(pendingRequests.complete({first, QString(Command::UserGroupsList), {{Key::Groups, QStringList{QStringLiteral("a")}}}}, handler));
		QVERIFY(handler == nullptr);
		// duplicate reply
		QVERIFY(pendingRequests.complete({first, QString(Command::UserGroupsList), {}}, handler) == false);

		const auto firstReply = pendingRequests.wait(first, QDeadlineTimer(100));
		QVERIFY(firstReply.has_value());
		QCOMPARE(firstReply->arguments.value(Key::Groups).toStringList(), QStringList{QStringLiteral("a")});

		// timeout, then late reply
		QVERIFY(pendingRequests.wait(second, QDeadlineTimer(50)).has_value() == false);
		QVERIFY(pendingRequests.complete({second, QString(Command::UserGroupsList), {}}, handler) == false);
		QCOMPARE(pendingRequests.count(), 0);

		// asynchronous request: the handler is handed out exactly once, errors match any command
		int handlerCalls = 0;
		const auto third = pendingRequests.add(QString(Command::DirectoryUpdate), [&handlerCalls](const Reply&) { ++handlerCalls; });
		QVERIFY(pendingRequests.complete(DirectoryBrokerMessage::error(third, Error::Timeout), handler));
		QVERIFY(handler != nullptr);
		handler({});
		handler = nullptr;
		QVERIFY(pendingRequests.complete({third, QString(Command::DirectoryUpdate), {}}, handler) == false);
		QCOMPARE(handlerCalls, 1);

		// a removed (timed out) asynchronous request discards its late reply
		const auto fourth = pendingRequests.add(QString(Command::DirectoryUpdate), [](const Reply&) {});
		QVERIFY(pendingRequests.remove(fourth).has_value());
		QVERIFY(pendingRequests.complete({fourth, QString(Command::DirectoryUpdate), {}}, handler) == false);
	}

	void serviceDirectory()
	{
		DummyDirectoryPlugin plugin(3, 4);
		DummyObjectDirectory* directory = nullptr;
		auto service = createService(plugin, &directory);

		const auto update = call(*service, Command::DirectoryUpdate);
		QVERIFY(update.isError() == false);
		QCOMPARE(update.arguments.value(Key::Objects).toList().size(), 3);
		QCOMPARE(update.arguments.value(Key::Generation).toInt(), 1);
		QCOMPARE(update.arguments.value(Key::NextCursor).toString(), QString());
		QCOMPARE(plugin.directoryInstantiations.load(), 1);

		// the backend is used in the directory worker thread only
		QVERIFY(directory != nullptr);
		QVERIFY(directory->usedThreads.isEmpty() == false);
		for (const auto thread : std::as_const(directory->usedThreads))
		{
			QVERIFY(thread != QThread::currentThread());
		}

		const auto location = DummyObjectDirectory::location(1);
		const auto fetch = call(*service, Command::DirectoryFetchObjects, {{Key::ObjectUid, location.uid().toString()}});
		QVERIFY(fetch.isError() == false);
		QCOMPARE(fetch.arguments.value(Key::Objects).toList().size(), 4);

		const auto host = DummyObjectDirectory::host(1, 2);
		const auto query = call(*service, Command::DirectoryQueryObjects,
								{{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("HostAddress")}, {Key::Value, host.hostAddress()}});
		QVERIFY(query.isError() == false);
		QCOMPARE(query.arguments.value(Key::Objects).toList().size(), 1);

		const auto parents = call(*service, Command::DirectoryQueryParents, {{Key::ObjectUid, host.uid().toString()}});
		QVERIFY(parents.isError() == false);
		const auto parentObjects = parents.arguments.value(Key::Objects).toList();
		QCOMPARE(parentObjects.size(), 1);
		QCOMPARE(DirectoryBrokerMessage::objectFromVariant(parentObjects.first())->uid(), location.uid());

		const auto mac = call(*service, Command::DirectoryQueryObjectAttribute,
							  {{Key::ObjectUid, host.uid().toString()}, {Key::Attribute, QStringLiteral("MacAddress")}});
		QVERIFY(mac.isError() == false);
		QCOMPARE(mac.arguments.value(Key::Value).toString(), host.macAddress());

		const auto typeAttribute = call(*service, Command::DirectoryQueryObjectAttribute,
										{{Key::ObjectUid, host.uid().toString()}, {Key::Attribute, QStringLiteral("Type")}});
		QCOMPARE(typeAttribute.errorCode(), QString(Error::BadRequest));

		// objects never returned before cannot be addressed
		const auto unknown = call(*service, Command::DirectoryQueryParents, {{Key::ObjectUid, QUuid::createUuid().toString()}});
		QCOMPARE(unknown.errorCode(), QString(Error::BadRequest));

		// the backend fails: no empty result
		directory->available = false;
		const auto failedQuery = call(*service, Command::DirectoryQueryObjects,
									  {{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("HostAddress")}, {Key::Value, host.hostAddress()}});
		QCOMPARE(failedQuery.errorCode(), QString(Error::Unavailable));
		const auto failedParents = call(*service, Command::DirectoryQueryParents, {{Key::ObjectUid, host.uid().toString()}});
		QCOMPARE(failedParents.errorCode(), QString(Error::Unavailable));

		QCOMPARE(plugin.directoryInstantiations.load(), 1);
	}

	// the service never resolves host names sent by clients (04 §2), whatever the directory
	void serviceLiteralHostAddresses()
	{
		const auto queryArguments = [](const QString& value) {
			return QVariantMap{{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("HostAddress")}, {Key::Value, value}};
		};

		DirectoryBrokerService service([]() { return new LoopbackHostDirectory; }, []() { return nullptr; });

		const auto hosts = [&](const QString& value) {
			const auto reply = call(service, Command::DirectoryQueryObjects, queryArguments(value));
			return reply.isError() ? -1 : int(reply.arguments.value(Key::Objects).toList().size());
		};

		QCOMPARE(hosts(QStringLiteral("127.0.0.1")), 1);
		QCOMPARE(hosts(QStringLiteral("PC1.example.org")), 1);
		// the session server sends fully qualified names: shortened without a lookup
		QCOMPARE(hosts(QStringLiteral("pc2.example.org")), 1);
		QCOMPARE(hosts(QStringLiteral("pc3.example.org")), 0);
		// names which would have to be resolved to match the address or the name of an object
		QCOMPARE(hosts(QStringLiteral("localhost")), 0);
		QCOMPARE(hosts(QStringLiteral("pc1")), 0);

		LoopbackHostDirectory directory;
		QVERIFY(directory.isHostNameResolutionEnabled());
		directory.setHostNameResolutionEnabled(false);
		QCOMPARE(directory.queryObjects(DirectoryObject::Type::Host, DirectoryObject::Attribute::HostAddress, QStringLiteral("localhost")).size(), 0);
		QCOMPARE(directory.queryObjects(DirectoryObject::Type::Host, DirectoryObject::Attribute::HostAddress, QStringLiteral("127.0.0.1")).size(), 1);
	}

	void serviceUserGroups()
	{
		DummyDirectoryPlugin plugin(1, 1, 3);
		auto service = createService(plugin);

		const auto groups = call(*service, Command::UserGroupsGroupsOfUser, {{Key::Username, QStringLiteral("teacher")}});
		QVERIFY(groups.isError() == false);
		QCOMPARE(groups.arguments.value(Key::Groups).toStringList(), (QStringList{QStringLiteral("group0"), QStringLiteral("group1")}));
		QCOMPARE(plugin.lastUsername, QStringLiteral("teacher"));

		const auto sid = call(*service, Command::UserGroupsGroupSecurityIdentifier, {{Key::GroupName, QStringLiteral("abc")}});
		QCOMPARE(sid.arguments.value(Key::Sid).toString(), QStringLiteral("S-1-5-21-3"));

		plugin.available = false;
		const auto failed = call(*service, Command::UserGroupsGroupsOfUser, {{Key::Username, QStringLiteral("teacher")}});
		QCOMPARE(failed.errorCode(), QString(Error::Unavailable));

		// no directory configured (e.g. central mode): every request fails
		DirectoryBrokerService unavailableService([]() { return nullptr; }, []() { return nullptr; });
		QCOMPARE(call(unavailableService, Command::DirectoryUpdate).errorCode(), QString(Error::Unavailable));
		QCOMPARE(call(unavailableService, Command::UserGroupsList).errorCode(), QString(Error::Unavailable));
	}

	void servicePaging()
	{
		// 20 × 500 = 10 000 hosts, listed by a master
		DummyDirectoryPlugin plugin(20, 500);
		auto service = createService(plugin);

		const QVariantMap arguments{{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}, {Key::Forwarded, true}};

		auto reply = call(*service, Command::DirectoryQueryObjects, arguments);
		QSet<QString> uids;
		int pages = 0;
		QString firstCursor;

		for (;;)
		{
			QVERIFY2(reply.isError() == false, describe(reply).prepend("page " + QByteArray::number(pages) + ": ").constData());
			const auto objects = reply.arguments.value(Key::Objects).toList();
			QVERIFY(objects.size() > 0);
			QVERIFY(objects.size() <= DirectoryBrokerLimits::MaximumObjectsPerPage);
			QVERIFY(jsonSize(reply) <= IpcProtocol::MaximumRecordPlaintextSize);
			for (const auto& object : objects)
			{
				uids.insert(object.toMap().value(QStringLiteral("Uid")).toString());
				// no DNs for masters
				QVERIFY(object.toMap().contains(QStringLiteral("DirectoryAddress")) == false);
			}
			++pages;

			const auto cursor = reply.arguments.value(Key::NextCursor).toString();
			if (cursor.isEmpty())
			{
				break;
			}
			if (firstCursor.isEmpty())
			{
				firstCursor = cursor;
			}
			auto nextArguments = arguments;
			nextArguments[Key::Cursor] = cursor;
			// stay below the request rate
			m_now += 100;
			reply = call(*service, Command::DirectoryQueryObjects, nextArguments);
		}

		QCOMPARE(uids.size(), 10000);
		QVERIFY(pages >= 10000 / DirectoryBrokerLimits::MaximumObjectsPerPage);

		// a finished cursor is gone
		auto finishedArguments = arguments;
		finishedArguments[Key::Cursor] = firstCursor;
		QCOMPARE(call(*service, Command::DirectoryQueryObjects, finishedArguments).errorCode(), QString(Error::BadRequest));

		// cursors expire after 60 s and are bound to their command and pool
		m_now += 1000;
		const auto fresh = call(*service, Command::DirectoryQueryObjects, arguments);
		const auto cursor = fresh.arguments.value(Key::NextCursor).toString();
		QVERIFY(cursor.isEmpty() == false);

		QCOMPARE(call(*service, Command::UserGroupsList, {{Key::Cursor, cursor}, {Key::Forwarded, true}}).errorCode(), QString(Error::BadRequest));
		auto ownArguments = arguments;
		ownArguments.remove(Key::Forwarded);
		ownArguments[Key::Cursor] = cursor;
		QCOMPARE(call(*service, Command::DirectoryQueryObjects, ownArguments).errorCode(), QString(Error::BadRequest));

		m_now += DirectoryBrokerLimits::CursorLifetime + 1;
		auto expiredArguments = arguments;
		expiredArguments[Key::Cursor] = cursor;
		QCOMPARE(call(*service, Command::DirectoryQueryObjects, expiredArguments).errorCode(), QString(Error::BadRequest));

		// cursors of other clients are not visible
		const auto otherFresh = call(*service, Command::DirectoryQueryObjects, arguments);
		auto otherArguments = arguments;
		otherArguments[Key::Cursor] = otherFresh.arguments.value(Key::NextCursor).toString();
		QCOMPARE(call(*service, Command::DirectoryQueryObjects, otherArguments, QStringLiteral("session2")).errorCode(), QString(Error::BadRequest));
	}

	void servicePagingLimits()
	{
		// more than MaximumResultItems objects
		DummyDirectoryPlugin plugin(41, 500);
		auto service = createService(plugin);

		const QVariantMap forwardedArguments{{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}, {Key::Forwarded, true}};
		const auto tooManyObjects = call(*service, Command::DirectoryQueryObjects, forwardedArguments);
		QVERIFY2(tooManyObjects.errorCode() == QString(Error::TooLarge), describe(tooManyObjects).constData());

		// the session server's own cursor pool (1 MiB) does not hold 10 000 objects
		DummyDirectoryPlugin mediumPlugin(20, 500);
		auto mediumService = createService(mediumPlugin);
		const auto tooLargeForPool = call(*mediumService, Command::DirectoryQueryObjects, {{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}});
		QVERIFY2(tooLargeForPool.errorCode() == QString(Error::TooLarge), describe(tooLargeForPool).constData());
	}

	void servicePkiEnrollmentClient()
	{
		// the PKI enrollment server reads the complete host list as an own query (with DNs): its
		// client has a cursor budget for MaximumResultItems objects and a higher request rate
		DummyDirectoryPlugin plugin(DirectoryBrokerLimits::MaximumResultItems / 500, 500);
		auto service = createService(plugin);
		const auto client = QString::fromLatin1(DirectoryBrokerLimits::PkiEnrollmentClient);
		const QVariantMap arguments{{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}};

		auto reply = call(*service, Command::DirectoryQueryObjects, arguments, client);
		int objectCount = 0;
		int pages = 0;
		for (;;)
		{
			QVERIFY2(reply.isError() == false, describe(reply).prepend("page " + QByteArray::number(pages) + ": ").constData());
			objectCount += int(reply.arguments.value(Key::Objects).toList().size());
			++pages;
			const auto cursor = reply.arguments.value(Key::NextCursor).toString();
			if (cursor.isEmpty())
			{
				break;
			}
			auto nextArguments = arguments;
			nextArguments[Key::Cursor] = cursor;
			// 50 pages per second
			m_now += 20;
			reply = call(*service, Command::DirectoryQueryObjects, nextArguments, client);
		}
		QCOMPARE(objectCount, DirectoryBrokerLimits::MaximumResultItems);

		// other clients keep the default budget
		QCOMPARE(call(*service, Command::DirectoryQueryObjects, arguments).errorCode(), QString(Error::TooLarge));
	}

	// a full cursor pool evicts its oldest cursor instead of failing (cursors abandoned by masters
	// must not block further listings), the session server's own cursors are not affected
	void serviceCursorEviction()
	{
		DummyDirectoryPlugin plugin(1, 400);
		auto service = createService(plugin);

		const QVariantMap ownArguments{{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}};
		auto forwardedArguments = ownArguments;
		forwardedArguments[Key::Forwarded] = true;

		const auto own = call(*service, Command::DirectoryQueryObjects, ownArguments);
		const auto ownCursor = own.arguments.value(Key::NextCursor).toString();
		QVERIFY(ownCursor.isEmpty() == false);

		QStringList forwardedCursors;
		for (int index = 0; index < DirectoryBrokerLimits::MaximumForwardedCursors + 5; ++index)
		{
			// stay below the request rate
			m_now += 100;
			const auto reply = call(*service, Command::DirectoryQueryObjects, forwardedArguments);
			QVERIFY(reply.isError() == false);
			forwardedCursors.append(reply.arguments.value(Key::NextCursor).toString());
		}

		// the oldest forwarded cursors were evicted, the newest are valid
		auto oldestArguments = forwardedArguments;
		oldestArguments[Key::Cursor] = forwardedCursors.first();
		m_now += 100;
		QCOMPARE(call(*service, Command::DirectoryQueryObjects, oldestArguments).errorCode(), QString(Error::BadRequest));

		auto newestArguments = forwardedArguments;
		newestArguments[Key::Cursor] = forwardedCursors.last();
		m_now += 100;
		QVERIFY(call(*service, Command::DirectoryQueryObjects, newestArguments).isError() == false);

		auto ownContinuation = ownArguments;
		ownContinuation[Key::Cursor] = ownCursor;
		m_now += 100;
		QVERIFY(call(*service, Command::DirectoryQueryObjects, ownContinuation).isError() == false);
	}

	// review probe scenario 4: objects known to one session survive large listings of another
	void serviceKnownObjectsPerClient()
	{
		DummyDirectoryPlugin plugin(40, 500);
		auto service = createService(plugin);

		const auto host = DummyObjectDirectory::host(0, 0);
		const auto query = call(*service, Command::DirectoryQueryObjects,
								{{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("HostAddress")}, {Key::Value, host.hostAddress()}});
		QCOMPARE(query.arguments.value(Key::Objects).toList().size(), 1);

		for (int index = 0; index < 2; ++index)
		{
			m_now += 1000;
			(void)call(*service, Command::DirectoryQueryObjects,
					   {{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}, {Key::Forwarded, true}},
					   QStringLiteral("session2"));
			(void)call(*service, Command::DirectoryQueryObjects,
					   {{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}, {Key::Forwarded, true}});
		}

		m_now += 1000;
		const auto parents = call(*service, Command::DirectoryQueryParents, {{Key::ObjectUid, host.uid().toString()}});
		QVERIFY2(parents.isError() == false, qPrintable(parents.errorMessage()));
		QCOMPARE(parents.arguments.value(Key::Objects).toList().size(), 1);

		// forwarded requests cannot address the session server's own objects and get no DNs
		const auto forwardedParents = call(*service, Command::DirectoryQueryParents,
										   {{Key::ObjectUid, host.uid().toString()}, {Key::Forwarded, true}}, QStringLiteral("session3"));
		QCOMPARE(forwardedParents.errorCode(), QString(Error::BadRequest));
		(void)call(*service, Command::DirectoryQueryObjects,
				   {{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("HostAddress")}, {Key::Value, host.hostAddress()}, {Key::Forwarded, true}},
				   QStringLiteral("session3"));
		QCOMPARE(call(*service, Command::DirectoryQueryObjectAttribute,
					  {{Key::ObjectUid, host.uid().toString()}, {Key::Attribute, QStringLiteral("DirectoryAddress")}, {Key::Forwarded, true}},
					  QStringLiteral("session3"))
					 .errorCode(),
				 QString(Error::BadRequest));
		QCOMPARE(call(*service, Command::DirectoryQueryObjectAttribute,
					  {{Key::ObjectUid, host.uid().toString()}, {Key::Attribute, QStringLiteral("MacAddress")}, {Key::Forwarded, true}},
					  QStringLiteral("session3"))
					 .arguments.value(Key::Value)
					 .toString(),
				 host.macAddress());
	}

	// review probe scenario 1: the session server's own (access control) queries are not delayed
	// by the forwarded queries of masters of the same session, other sessions are not starved
	void serviceOwnRequestsFirst()
	{
		DummyDirectoryPlugin plugin(2, 3);
		DummyObjectDirectory* directory = nullptr;
		auto service = createService(plugin, &directory);
		service->setRequestTimeout(3000);
		QVERIFY(call(*service, Command::DirectoryUpdate).isError() == false);

		directory->delay = 500;
		QStringList completionOrder;
		for (int index = 0; index < DirectoryBrokerLimits::MaximumForwardedOutstandingRequests; ++index)
		{
			service->handleRequest(QStringLiteral("session1"),
								   {quint32(10 + index), QString(Command::DirectoryQueryObjects), {{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}, {Key::Forwarded, true}}},
								   [&completionOrder](const Reply& reply) {
				completionOrder.append(reply.isError() ? reply.errorCode() : QStringLiteral("forwarded"));
			});
		}
		QTest::qWait(50);

		QElapsedTimer timer;
		timer.start();
		qint64 ownDuration = -1;
		qint64 otherDuration = -1;
		service->handleRequest(QStringLiteral("session1"), {20, QString(Command::UserGroupsGroupsOfUser), {{Key::Username, QStringLiteral("teacher")}}},
							   [&](const Reply& reply) {
			completionOrder.append(reply.isError() ? reply.errorCode() : QStringLiteral("own"));
			ownDuration = timer.elapsed();
		});
		service->handleRequest(QStringLiteral("session2"), {30, QString(Command::UserGroupsGroupsOfUser), {{Key::Username, QStringLiteral("teacher")}}},
							   [&](const Reply& reply) {
			completionOrder.append(reply.isError() ? reply.errorCode() : QStringLiteral("other"));
			otherDuration = timer.elapsed();
		});

		QVERIFY(QTest::qWaitFor([&completionOrder]() { return completionOrder.size() == 5; }, 5000));
		// only the forwarded query already running is ahead of them
		QCOMPARE(completionOrder.mid(0, 3), (QStringList{QStringLiteral("forwarded"), QStringLiteral("own"), QStringLiteral("other")}));
		QVERIFY(ownDuration < 1000);
		QVERIFY(otherDuration < 1000);
		QVERIFY(completionOrder.contains(QString(Error::Timeout)) == false);
	}

	// timed out requests are aborted cooperatively and do not occupy the worker
	void serviceCooperativeAbort()
	{
		DummyDirectoryPlugin plugin(2, 3);
		DummyObjectDirectory* directory = nullptr;
		auto service = createService(plugin, &directory);
		QVERIFY(call(*service, Command::DirectoryUpdate).isError() == false);
		QVERIFY(DirectoryBrokerService::isCurrentRequestCancelled() == false);

		service->setRequestTimeout(100);
		directory->delay = 5000;
		const auto slow = call(*service, Command::DirectoryQueryObjects, {{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}});
		QCOMPARE(slow.errorCode(), QString(Error::Timeout));

		service->setRequestTimeout(DirectoryBrokerLimits::RequestTimeout);
		QElapsedTimer timer;
		timer.start();
		QVERIFY(call(*service, Command::UserGroupsList).isError() == false);
		QVERIFY(timer.elapsed() < 1000);
		QCOMPARE(directory->abortedQueries.load(), 1);
	}

	// concurrent directory updates are answered by one update
	void serviceCoalescedUpdates()
	{
		DummyDirectoryPlugin plugin(2, 3);
		DummyObjectDirectory* directory = nullptr;
		auto service = createService(plugin, &directory);
		QVERIFY(call(*service, Command::DirectoryUpdate).isError() == false);
		QCOMPARE(directory->updateCount.load(), 1);

		directory->updateDelay = 300;
		QList<Reply> replies;
		for (int index = 0; index < 3; ++index)
		{
			service->handleRequest(QStringLiteral("session%1").arg(index), {quint32(index), QString(Command::DirectoryUpdate), {}},
								   [&replies](const Reply& reply) { replies.append(reply); });
		}
		QVERIFY(QTest::qWaitFor([&replies]() { return replies.size() == 3; }, 5000));
		for (const auto& reply : std::as_const(replies))
		{
			QVERIFY(reply.isError() == false);
			QCOMPARE(reply.arguments.value(Key::Objects).toList().size(), 2);
		}
		QCOMPARE(directory->updateCount.load(), 2);

		// later requests trigger a new update
		directory->updateDelay = 0;
		const auto later = call(*service, Command::DirectoryUpdate);
		QVERIFY(later.isError() == false);
		QVERIFY(later.arguments.value(Key::Generation).toInt() > replies.first().arguments.value(Key::Generation).toInt());
	}

	// re-review N4: a failed or aborted update is neither returned nor reused for coalesced requests
	void serviceFailedUpdates()
	{
		DummyDirectoryPlugin plugin(4, 3);
		DummyObjectDirectory* directory = nullptr;
		auto service = createService(plugin, &directory);
		const auto first = call(*service, Command::DirectoryUpdate);
		QCOMPARE(first.arguments.value(Key::Objects).toList().size(), 4);
		const auto generation = first.arguments.value(Key::Generation).toInt();

		directory->updateFails = true;
		directory->updateDelay = 200;
		QList<Reply> replies;
		for (int index = 0; index < 3; ++index)
		{
			service->handleRequest(QStringLiteral("session%1").arg(index), {quint32(index), QString(Command::DirectoryUpdate), {}},
								   [&replies](const Reply& reply) { replies.append(reply); });
		}
		QVERIFY(QTest::qWaitFor([&replies]() { return replies.size() == 3; }, 5000));
		for (const auto& reply : std::as_const(replies))
		{
			QCOMPARE(reply.errorCode(), QString(Error::Unavailable));
		}
		// not coalesced with the failed update
		QCOMPARE(directory->updateCount.load(), 4);

		// aborted (timed out) update
		directory->updateFails = false;
		directory->updateDelay = 2000;
		service->setRequestTimeout(100);
		QCOMPARE(call(*service, Command::DirectoryUpdate).errorCode(), QString(Error::Timeout));

		service->setRequestTimeout(DirectoryBrokerLimits::RequestTimeout);
		directory->updateDelay = 0;
		m_now += 1000;
		const auto later = call(*service, Command::DirectoryUpdate);
		QCOMPARE(later.arguments.value(Key::Objects).toList().size(), 4);
		QCOMPARE(later.arguments.value(Key::Generation).toInt(), generation + 1);
	}

	// re-review N6: forwarded requests have a shorter execution budget than the request timeout
	void serviceForwardedExecutionBudget()
	{
		DummyDirectoryPlugin plugin(2, 3);
		DummyObjectDirectory* directory = nullptr;
		auto service = createService(plugin, &directory);
		QVERIFY(call(*service, Command::DirectoryUpdate).isError() == false);
		service->setForwardedExecutionBudget(200);

		directory->delay = 2000;
		QElapsedTimer timer;
		timer.start();
		const auto forwarded = call(*service, Command::DirectoryQueryObjects,
									{{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}, {Key::Forwarded, true}});
		QCOMPARE(forwarded.errorCode(), QString(Error::Unavailable));
		QVERIFY(timer.elapsed() < 1500);
		QCOMPARE(directory->abortedQueries.load(), 1);

		// own requests are not limited by it
		directory->delay = 400;
		const auto own = call(*service, Command::DirectoryQueryObjects,
							  {{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("None")}});
		QVERIFY(own.isError() == false);
		QCOMPARE(directory->abortedQueries.load(), 1);
	}

	// a backend waiting in a nested event loop (e.g. for a network reply) does not let other jobs
	// run within its job: they run after it in priority order, and the waiting job keeps its
	// cancellation and execution deadline
	void serviceNestedEventLoop()
	{
		DummyDirectoryPlugin plugin(2, 3);
		DummyObjectDirectory* directory = nullptr;
		auto service = createService(plugin, &directory);
		QVERIFY(call(*service, Command::DirectoryUpdate).isError() == false);

		directory->nestedEventLoop = true;
		directory->gatedValue = QStringLiteral("own1");
		directory->delayByValue = {{QStringLiteral("own1"), 0}, {QStringLiteral("forwarded"), 100}, {QStringLiteral("own2"), 100},
								   {QStringLiteral("timeout"), 8000}, {QStringLiteral("next1"), 0},
								   {QStringLiteral("budget"), 8000}, {QStringLiteral("next2"), 0}};

		QHash<QString, Reply> replies;
		const auto request = [&service, &replies](const QString& value, bool forwarded) {
			static quint32 requestId = 1000;
			QVariantMap arguments{{Key::Type, QStringLiteral("Host")}, {Key::Attribute, QStringLiteral("Name")}, {Key::Value, value}};
			if (forwarded)
			{
				arguments[Key::Forwarded] = true;
			}
			service->handleRequest(QStringLiteral("session1"), {++requestId, QString(Command::DirectoryQueryObjects), arguments},
								   [&replies, value](const Reply& reply) { replies[value] = reply; });
		};
		const auto waitForLogEntry = [directory](const QString& entry) {
			return QTest::qWaitFor([directory, entry]() { return directory->executionLog().contains(entry); }, 5000);
		};
		const auto logIndex = [directory](const QString& entry) {
			return directory->executionLog().indexOf(entry);
		};

		// jobs queued while a job waits run after it, own requests before forwarded ones
		request(QStringLiteral("own1"), false);
		QVERIFY(waitForLogEntry(QStringLiteral("start:own1")));
		request(QStringLiteral("forwarded"), true);
		request(QStringLiteral("own2"), false);
		// let the worker process the invocations of the queued jobs while own1 waits
		QTest::qWait(100);
		directory->gateReleased = true;
		QVERIFY(QTest::qWaitFor([&replies]() { return replies.size() == 3; }, 5000));
		QCOMPARE(directory->executionLog(),
				 (QStringList{QStringLiteral("start:own1"), QStringLiteral("end:own1"), QStringLiteral("start:own2"),
							  QStringLiteral("end:own2"), QStringLiteral("start:forwarded"), QStringLiteral("end:forwarded")}));
		for (const auto& reply : std::as_const(replies))
		{
			QVERIFY2(reply.isError() == false, describe(reply).constData());
		}

		// a job that ran meanwhile cannot clear the cancellation (timeout) of the waiting job
		QElapsedTimer timer;
		timer.start();
		service->setRequestTimeout(1000);
		request(QStringLiteral("timeout"), false);
		service->setRequestTimeout(DirectoryBrokerLimits::RequestTimeout);
		QVERIFY(waitForLogEntry(QStringLiteral("start:timeout")));
		request(QStringLiteral("next1"), false);
		QVERIFY(waitForLogEntry(QStringLiteral("end:next1")));
		QVERIFY(logIndex(QStringLiteral("aborted:timeout")) >= 0);
		QVERIFY(timer.elapsed() < 5000);
		QVERIFY(logIndex(QStringLiteral("aborted:timeout")) < logIndex(QStringLiteral("start:next1")));
		QVERIFY(QTest::qWaitFor([&replies]() { return replies.contains(QStringLiteral("next1")); }, 5000));
		QCOMPARE(replies.value(QStringLiteral("timeout")).errorCode(), QString(Error::Timeout));
		QVERIFY(replies.value(QStringLiteral("next1")).isError() == false);

		// nor the execution deadline of a waiting forwarded job
		service->setForwardedExecutionBudget(1000);
		timer.restart();
		request(QStringLiteral("budget"), true);
		QVERIFY(waitForLogEntry(QStringLiteral("start:budget")));
		request(QStringLiteral("next2"), false);
		QVERIFY(waitForLogEntry(QStringLiteral("end:next2")));
		QVERIFY(logIndex(QStringLiteral("aborted:budget")) >= 0);
		QVERIFY(timer.elapsed() < 5000);
		QVERIFY(logIndex(QStringLiteral("aborted:budget")) < logIndex(QStringLiteral("start:next2")));
		QVERIFY(QTest::qWaitFor([&replies]() { return replies.contains(QStringLiteral("budget")) && replies.contains(QStringLiteral("next2")); }, 5000));
		QCOMPARE(replies.value(QStringLiteral("budget")).errorCode(), QString(Error::Unavailable));
		QVERIFY(replies.value(QStringLiteral("next2")).isError() == false);
		QCOMPARE(directory->abortedQueries.load(), 2);
	}

	// a backend that could not be created is tried again later (no latched failure)
	void serviceBackendRetry()
	{
		DummyDirectoryPlugin plugin(2, 3);
		int factoryCalls = 0;
		bool available = false;
		DirectoryBrokerService service(
			[&]() -> ObjectDirectory* {
			++factoryCalls;
			return available ? plugin.createObjectDirectory(nullptr) : nullptr;
		},
			[&]() -> UserGroupsBackendInterface* { return available ? &plugin : nullptr; },
			[this]() { return m_now; });
		service.setBackendRetryInterval(200);

		QCOMPARE(call(service, Command::DirectoryUpdate).errorCode(), QString(Error::Unavailable));
		QCOMPARE(call(service, Command::DirectoryUpdate).errorCode(), QString(Error::Unavailable));
		QCOMPARE(factoryCalls, 1);
		QCOMPARE(call(service, Command::UserGroupsList).errorCode(), QString(Error::Unavailable));

		available = true;
		QTest::qWait(250);
		QVERIFY(call(service, Command::DirectoryUpdate).isError() == false);
		QVERIFY(call(service, Command::UserGroupsList).isError() == false);
		QCOMPARE(factoryCalls, 2);
	}

	// the PKI name binding queries the broker of the running service (all pages), from another thread
	void serviceDataManagerQueryDirectoryObjects()
	{
		using Type = DirectoryObject::Type;
		using Attribute = DirectoryObject::Attribute;

		QVERIFY(ServiceDataManager::queryDirectoryObjects(Type::Host, Attribute::None, {}, 1000).has_value() == false);

		DummyDirectoryPlugin plugin(3, 400);
		{
			ServiceDataManager manager([&plugin]() { return plugin.createObjectDirectory(nullptr); },
									   [&plugin]() -> UserGroupsBackendInterface* { return &plugin; });

			const auto hosts = ServiceDataManager::queryDirectoryObjects(Type::Host, Attribute::None, {}, 10000);
			QVERIFY(hosts.has_value());
			QCOMPARE(hosts->size(), 3 * 400);
			QCOMPARE(hosts->last().name(), DummyObjectDirectory::host(2, 399).name());
			QCOMPARE(hosts->last().hostAddress(), DummyObjectDirectory::host(2, 399).hostAddress());

			const auto named = ServiceDataManager::queryDirectoryObjects(Type::Host, Attribute::HostAddress,
																		 QStringLiteral("PC1-7.example.org"), 10000);
			QVERIFY(named.has_value());
			QCOMPARE(named->size(), 1);
			QCOMPARE(named->constFirst().name(), QStringLiteral("pc1-7"));

			QVERIFY(ServiceDataManager::queryDirectoryObjects(Type::Host, Attribute::HostAddress,
															  QString(DirectoryBrokerLimits::MaximumStringSize + 1, QLatin1Char('a')), 10000)
						.has_value() == false);
		}

		// the service stopped
		QVERIFY(ServiceDataManager::queryDirectoryObjects(Type::Host, Attribute::None, {}, 1000).has_value() == false);
	}

	// a directory that can't be created fails the query
	void serviceDataManagerQueryWithoutDirectory()
	{
		ServiceDataManager manager([]() -> ObjectDirectory* { return nullptr; },
								   []() -> UserGroupsBackendInterface* { return nullptr; });
		QVERIFY(ServiceDataManager::queryDirectoryObjects(DirectoryObject::Type::Host, DirectoryObject::Attribute::None, {}, 5000)
					.has_value() == false);
	}

	void serviceGroupsPaging()
	{
		DummyDirectoryPlugin plugin(1, 1, 5000);
		auto service = createService(plugin);

		auto reply = call(*service, Command::UserGroupsList, {{Key::QueryDomainGroups, false}});
		QStringList groups;
		for (;;)
		{
			QVERIFY(reply.isError() == false);
			const auto page = reply.arguments.value(Key::Groups).toStringList();
			QVERIFY(page.size() <= DirectoryBrokerLimits::MaximumGroupsPerPage);
			QVERIFY(jsonSize(reply) <= IpcProtocol::MaximumRecordPlaintextSize);
			groups.append(page);
			const auto cursor = reply.arguments.value(Key::NextCursor).toString();
			if (cursor.isEmpty())
			{
				break;
			}
			reply = call(*service, Command::UserGroupsList, {{Key::QueryDomainGroups, false}, {Key::Cursor, cursor}});
		}

		QCOMPARE(groups.size(), 5000);
		QCOMPARE(groups.last(), QStringLiteral("group4999"));
	}

	void serviceRateLimit()
	{
		DummyDirectoryPlugin plugin;
		auto service = createService(plugin);

		for (int index = 0; index < DirectoryBrokerLimits::MaximumRequestsPerSecond; ++index)
		{
			QVERIFY(call(*service, Command::UserGroupsList).isError() == false);
		}
		QCOMPARE(call(*service, Command::UserGroupsList).errorCode(), QString(Error::RateLimited));
		// other sessions are not affected
		QVERIFY(call(*service, Command::UserGroupsList, {}, QStringLiteral("session2")).isError() == false);

		m_now += 1000;
		QVERIFY(call(*service, Command::UserGroupsList).isError() == false);
	}

	void serviceOutstandingRequests()
	{
		DummyDirectoryPlugin plugin;
		plugin.delay = 200;
		auto service = createService(plugin);

		QList<Reply> replies;
		for (int index = 0; index < DirectoryBrokerLimits::MaximumOutstandingRequests + 1; ++index)
		{
			service->handleRequest(QStringLiteral("session1"), {quint32(index), QString(Command::UserGroupsGroupsOfUser), {{Key::Username, QStringLiteral("u")}}},
								   [&replies](const Reply& reply) { replies.append(reply); });
		}

		// the fifth is refused immediately
		QCOMPARE(replies.size(), 1);
		QCOMPARE(replies.first().errorCode(), QString(Error::RateLimited));
		QCOMPARE(replies.first().requestId, quint32(DirectoryBrokerLimits::MaximumOutstandingRequests));

		QVERIFY(QTest::qWaitFor([&replies]() { return replies.size() == DirectoryBrokerLimits::MaximumOutstandingRequests + 1; }, 5000));
		for (int index = 1; index < replies.size(); ++index)
		{
			QVERIFY(replies.at(index).isError() == false);
		}
	}

	void serviceTimeout()
	{
		DummyDirectoryPlugin plugin;
		plugin.delay = 500;
		auto service = createService(plugin);
		service->setRequestTimeout(100);

		int calls = 0;
		Reply reply;
		service->handleRequest(QStringLiteral("session1"), {5, QString(Command::UserGroupsGroupsOfUser), {{Key::Username, QStringLiteral("u")}}},
							   [&calls, &reply](const Reply& result) {
			++calls;
			reply = result;
		});

		QVERIFY(QTest::qWaitFor([&calls]() { return calls > 0; }, 2000));
		QCOMPARE(reply.errorCode(), QString(Error::Timeout));
		QCOMPARE(reply.requestId, 5u);

		// the late result is discarded
		QTest::qWait(800);
		QCOMPARE(calls, 1);

		// the outstanding slot was released
		plugin.delay = 0;
		QVERIFY(call(*service, Command::UserGroupsList).isError() == false);
	}

	void serviceRoundRobin()
	{
		DummyDirectoryPlugin plugin;
		plugin.delay = 100;
		auto service = createService(plugin);

		QStringList completionOrder;
		for (int index = 0; index < DirectoryBrokerLimits::MaximumOutstandingRequests; ++index)
		{
			service->handleRequest(QStringLiteral("busy"), {quint32(index), QString(Command::UserGroupsGroupsOfUser), {{Key::Username, QStringLiteral("u")}}},
								   [&completionOrder](const Reply&) { completionOrder.append(QStringLiteral("busy")); });
		}
		service->handleRequest(QStringLiteral("other"), {99, QString(Command::UserGroupsGroupsOfUser), {{Key::Username, QStringLiteral("u")}}},
							   [&completionOrder](const Reply&) { completionOrder.append(QStringLiteral("other")); });

		QVERIFY(QTest::qWaitFor([&completionOrder]() { return completionOrder.size() == 5; }, 5000));
		// besides the running job, at most one queued job of the busy session is taken before the
		// other session's job (first-come-first-served would make it the last one)
		QVERIFY(completionOrder.indexOf(QStringLiteral("other")) <= 2);
	}

	void serviceRemoveClient()
	{
		DummyDirectoryPlugin plugin;
		plugin.delay = 100;
		auto service = createService(plugin);

		int calls = 0;
		service->handleRequest(QStringLiteral("session1"), {1, QString(Command::UserGroupsGroupsOfUser), {{Key::Username, QStringLiteral("u")}}},
							   [&calls](const Reply&) { ++calls; });
		service->removeClient(QStringLiteral("session1"));
		QTest::qWait(300);
		QCOMPARE(calls, 0);
	}

	void placement()
	{
		using Component = VeyonCore::Component;
		using Mode = VeyonCore::DirectoryBrokerMode;
		using Placement = DirectoryBrokerClient::Placement;

		// backends without secrets stay in-process everywhere
		for (const auto component : {Component::Server, Component::Worker, Component::Master, Component::Service})
		{
			QCOMPARE(DirectoryBrokerClient::placement(component, Mode::Required, false, false, true), Placement::InProcess);
		}

		// veyon-server and veyon-worker never, regardless of mode and privilege
		for (const auto mode : {Mode::Auto, Mode::Required, Mode::Disabled})
		{
			QCOMPARE(DirectoryBrokerClient::placement(Component::Server, mode, true, true, true), Placement::Broker);
			QCOMPARE(DirectoryBrokerClient::placement(Component::Worker, mode, true, true, true), Placement::Broker);
		}

		// the service runs the backend, except in central mode
		QCOMPARE(DirectoryBrokerClient::placement(Component::Service, Mode::Auto, true, true, true), Placement::InProcess);
		QCOMPARE(DirectoryBrokerClient::placement(Component::Service, Mode::Auto, true, true, false), Placement::Broker);

		// unprivileged master: broker in Auto and Required (the secret is never readable there)
		QCOMPARE(DirectoryBrokerClient::placement(Component::Master, Mode::Auto, true, false, true), Placement::Broker);
		QCOMPARE(DirectoryBrokerClient::placement(Component::Master, Mode::Required, true, false, true), Placement::Broker);
		QCOMPARE(DirectoryBrokerClient::placement(Component::Master, Mode::Disabled, true, false, true), Placement::InProcess);

		// elevated configurator/CLI with access to the SecretStore
		QCOMPARE(DirectoryBrokerClient::placement(Component::Configurator, Mode::Auto, true, true, true), Placement::InProcess);
		QCOMPARE(DirectoryBrokerClient::placement(Component::CLI, Mode::Required, true, true, true), Placement::InProcess);
		QCOMPARE(DirectoryBrokerClient::placement(Component::CLI, Mode::Required, true, false, true), Placement::Broker);
	}

	void localHost()
	{
		QVERIFY(DirectoryBrokerClient::isLocalHost(QStringLiteral("localhost")));
		QVERIFY(DirectoryBrokerClient::isLocalHost(QStringLiteral("LocalHost")));
		QVERIFY(DirectoryBrokerClient::isLocalHost(QStringLiteral("127.0.0.1")));
		QVERIFY(DirectoryBrokerClient::isLocalHost(QStringLiteral("::1")));
		QVERIFY(DirectoryBrokerClient::isLocalHost(QStringLiteral("broker.example.org")) == false);
		QVERIFY(DirectoryBrokerClient::isLocalHost(QStringLiteral("10.0.0.1")) == false);
		QVERIFY(DirectoryBrokerClient::isLocalHost(QStringLiteral("localhost.example.org")) == false);
		QVERIFY(DirectoryBrokerClient::isLocalHost(QString()) == false);
	}

	void requiredModeBrokerDown()
	{
		DummyDirectoryPlugin plugin;
		const auto client = std::make_shared<TestBrokerClient>(nullptr);

		std::unique_ptr<ObjectDirectory> directory(
			ObjectDirectoryManager::createDirectory(&plugin, DirectoryBrokerClient::Placement::Broker,
													[client]() { return client; }, nullptr));
		QVERIFY(qobject_cast<RemoteObjectDirectory*>(directory.get()) != nullptr);

		directory->update();
		QVERIFY(QTest::qWaitFor([&directory]() {
			return qobject_cast<RemoteObjectDirectory*>(directory.get())->status() == RemoteObjectDirectory::Status::Failed;
		}, 2000));

		// visible error state, no backend instantiation
		const auto& objects = directory->objects(directory->rootObject());
		QCOMPARE(objects.size(), 1);
		QCOMPARE(objects.first().type(), DirectoryObject::Type::Label);
		QVERIFY(qobject_cast<RemoteObjectDirectory*>(directory.get())->errorString().isEmpty() == false);
		QCOMPARE(plugin.directoryInstantiations.load(), 0);

		// fail closed
		QVERIFY(directory->tryQueryObjects(DirectoryObject::Type::Host, DirectoryObject::Attribute::HostAddress,
										   QStringLiteral("pc0-0.example.org"))
					.has_value() == false);
		QVERIFY(directory->tryQueryParents(DummyObjectDirectory::host(0, 0)).has_value() == false);
		QVERIFY(directory->queryObjects(DirectoryObject::Type::Host, DirectoryObject::Attribute::None, {}).isEmpty());

		// in-process placement instantiates the backend
		std::unique_ptr<ObjectDirectory> localDirectory(
			ObjectDirectoryManager::createDirectory(&plugin, DirectoryBrokerClient::Placement::InProcess,
													[client]() { return client; }, nullptr));
		QCOMPARE(plugin.directoryInstantiations.load(), 1);
	}

	void remoteDirectory()
	{
		DummyDirectoryPlugin plugin(2, 3);
		auto service = createService(plugin);
		const auto client = std::make_shared<TestBrokerClient>(service.get());

		RemoteObjectDirectory directory(client, nullptr);
		QCOMPARE(directory.status(), RemoteObjectDirectory::Status::Idle);
		QSignalSpy statusChanged(&directory, &RemoteObjectDirectory::statusChanged);
		directory.update();
		// busy item until the broker answers (09-ui.md §7)
		QCOMPARE(directory.status(), RemoteObjectDirectory::Status::Connecting);
		QCOMPARE(directory.objects(directory.rootObject()).size(), 1);
		QCOMPARE(directory.objects(directory.rootObject()).first().type(), DirectoryObject::Type::Label);
		QVERIFY(directory.objects(directory.rootObject()).first().name().contains(QLatin1String("Connecting to directory service")));
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.childCount(directory.rootId()) == 2; }, 2000));
		QVERIFY(directory.errorString().isEmpty());
		QCOMPARE(directory.status(), RemoteObjectDirectory::Status::Ready);
		QCOMPARE(statusChanged.count(), 2);
		QCOMPARE(directory.generation(), 1);

		const auto location = directory.objects(directory.rootObject()).first();
		directory.fetchObjects(location);
		QVERIFY(QTest::qWaitFor([&directory, &location]() { return directory.childCount(location.modelId()) == 3; }, 2000));

		const auto host = DummyObjectDirectory::host(1, 2);
		const auto hosts = directory.tryQueryObjects(DirectoryObject::Type::Host, DirectoryObject::Attribute::HostAddress, host.hostAddress());
		QVERIFY(hosts.has_value());
		QCOMPARE(hosts->size(), 1);
		QVERIFY(hosts->first().exactMatch(host));

		const auto parents = directory.tryQueryParents(hosts->first());
		QVERIFY(parents.has_value());
		QCOMPARE(parents->size(), 1);
		QCOMPARE(parents->first().name(), QStringLiteral("Room 1"));

		QCOMPARE(directory.queryObjectAttribute(host.uid(), DirectoryObject::Attribute::MacAddress).toString(), host.macAddress());

		// invalid query values are not sent
		const auto requests = client->requestCount;
		QVERIFY(directory.tryQueryObjects(DirectoryObject::Type::Host, DirectoryObject::Attribute::Name, longString(300)).has_value() == false);
		QCOMPARE(client->requestCount, requests);

		// broker goes down: error label next to the objects loaded before, queries fail
		const auto labels = [&directory]() {
			QStringList names;
			const auto objects = directory.objects(directory.rootObject());
			for (const auto& object : objects)
			{
				if (object.type() == DirectoryObject::Type::Label)
				{
					names.append(object.name());
				}
			}
			return names;
		};
		client->available = false;
		directory.update();
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.errorString().isEmpty() == false; }, 2000));
		QCOMPARE(directory.objects(directory.rootObject()).size(), 3);
		QCOMPARE(labels().size(), 1);
		QVERIFY(labels().first().contains(QLatin1String("broker down")));
		QCOMPARE(directory.status(), RemoteObjectDirectory::Status::Failed);
		QVERIFY(directory.tryQueryParents(host).has_value() == false);
		QVERIFY(directory.queryObjectAttribute(host.uid(), DirectoryObject::Attribute::MacAddress).isValid() == false);

		// retry shows the busy item, as long as the broker is not available the error again
		directory.retry();
		QCOMPARE(directory.status(), RemoteObjectDirectory::Status::Connecting);
		QVERIFY(directory.errorString().isEmpty());
		QCOMPARE(labels().size(), 1);
		QVERIFY(labels().first().contains(QLatin1String("Connecting to directory service")));
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.status() == RemoteObjectDirectory::Status::Failed; }, 2000));

		// retry while an update (timer, F5) is already pending: busy item too, but no second request (B9)
		const auto requestsBeforeUpdate = client->sentRequestCount;
		directory.update();
		QCOMPARE(client->sentRequestCount, requestsBeforeUpdate + 1);
		const auto requestsBeforeRetry = client->sentRequestCount;
		directory.retry();
		QCOMPARE(directory.status(), RemoteObjectDirectory::Status::Connecting);
		QVERIFY(directory.errorString().isEmpty());
		QCOMPARE(labels().size(), 1);
		QVERIFY(labels().first().contains(QLatin1String("Connecting to directory service")));
		QCOMPARE(client->sentRequestCount, requestsBeforeRetry);
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.status() == RemoteObjectDirectory::Status::Failed; }, 2000));

		// and recovers
		client->available = true;
		directory.retry();
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.errorString().isEmpty(); }, 2000));
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.childCount(directory.rootId()) == 2; }, 2000));
		QVERIFY(labels().isEmpty());
	}

	// an outage of the broker must not remove the objects loaded before: the master would drop the
	// computers with their connections, selection and running features
	void remoteDirectoryKeepsObjectsDuringOutage()
	{
		DummyDirectoryPlugin plugin(3, 2);
		auto service = createService(plugin);
		const auto client = std::make_shared<TestBrokerClient>(service.get());

		RemoteObjectDirectory directory(client, nullptr);
		QVERIFY(directory.hasLoadedObjects() == false);
		directory.update();
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.status() == RemoteObjectDirectory::Status::Ready; }, 2000));
		QVERIFY(directory.hasLoadedObjects());
		const auto location = [&directory](int index) { return directory.objects(directory.rootObject()).at(index); };
		directory.fetchObjects(location(0));
		directory.fetchObjects(location(1));
		QVERIFY(QTest::qWaitFor([&]() { return location(0).isPopulated() && location(1).isPopulated(); }, 2000));
		const auto locationsBefore = directory.objects(directory.rootObject());
		const auto hostsBefore = directory.objects(location(0));
		QCOMPARE(hostsBefore.size(), 2);

		// removed objects: labels only
		int removedObjects = 0;
		int removedRootObjects = 0;
		connect(&directory, &ObjectDirectory::objectsAboutToBeRemoved, this, [&](DirectoryObject::ModelId parentId, int index, int count) {
			Q_UNUSED(index)
			if (parentId == directory.rootId())
			{
				removedRootObjects += count;
				QCOMPARE(directory.objects(directory.rootObject()).at(index).type(), DirectoryObject::Type::Label);
			}
			else
			{
				removedObjects += count;
			}
		});
		QSignalSpy objectsInserted(&directory, &ObjectDirectory::objectsInserted);

		const auto sameObjects = [&]() {
			const auto locations = directory.objects(directory.rootObject()).mid(0, locationsBefore.size());
			if (locations.size() != locationsBefore.size() || directory.objects(location(0)).size() != hostsBefore.size())
			{
				return false;
			}
			for (int index = 0; index < locations.size(); ++index)
			{
				if (locations.at(index).exactMatch(locationsBefore.at(index)) == false ||
					(locationsBefore.at(index).isPopulated() && locations.at(index).isPopulated() == false))
				{
					return false;
				}
			}
			return directory.objects(location(0)).first().exactMatch(hostsBefore.first());
		};

		// failed update (timer, F5)
		client->available = false;
		directory.update();
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.status() == RemoteObjectDirectory::Status::Failed; }, 2000));
		QVERIFY(directory.errorString().contains(QLatin1String("broker down")));
		QVERIFY(sameObjects());
		QCOMPARE(directory.objects(directory.rootObject()).size(), locationsBefore.size() + 1);
		QCOMPARE(directory.objects(directory.rootObject()).last().type(), DirectoryObject::Type::Label);
		QCOMPARE(objectsInserted.count(), 1);

		// further failed updates and retries, a failed fetch of a location not fetched before
		directory.update();
		QTest::qWait(50);
		directory.retry();
		QCOMPARE(directory.status(), RemoteObjectDirectory::Status::Connecting);
		QVERIFY(sameObjects());
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.status() == RemoteObjectDirectory::Status::Failed; }, 2000));
		directory.fetchObjects(location(2));
		QTest::qWait(50);
		QVERIFY(sameObjects());
		QCOMPARE(directory.objects(directory.rootObject()).size(), locationsBefore.size() + 1);
		QCOMPARE(removedObjects, 0);

		// recovery: updated in place, the locations fetched before are fetched again
		client->available = true;
		const auto requests = client->sentRequestCount;
		directory.retry();
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.status() == RemoteObjectDirectory::Status::Ready; }, 2000));
		QVERIFY(directory.errorString().isEmpty());
		QVERIFY(QTest::qWaitFor([&]() { return directory.childCount(location(2).modelId()) == 2; }, 5000));
		QVERIFY(QTest::qWaitFor([&]() { return client->sentRequestCount == requests + 4; }, 2000));
		QTest::qWait(50);
		QCOMPARE(client->sentRequestCount, requests + 4);
		QVERIFY(sameObjects());
		QCOMPARE(directory.objects(directory.rootObject()).size(), locationsBefore.size());
		QCOMPARE(removedObjects, 0);
		QVERIFY(removedRootObjects >= 1);

		// a restart of the service (its generation starts again) is handled like that as well
		for (int index = 0; index < 2; ++index)
		{
			m_now += 60000;
			const auto generation = directory.generation();
			directory.update();
			QVERIFY(QTest::qWaitFor([&]() { return directory.generation() > generation; }, 2000));
			// with the objects of the three locations loaded before
			QVERIFY(QTest::qWaitFor([&]() { return client->sentRequestCount == requests + 4 + 4 * (index + 1); }, 2000));
		}
		QTest::qWait(50);
		QCOMPARE(client->sentRequestCount, requests + 12);

		auto restartedService = createService(plugin);
		client->setService(restartedService.get());
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return directory.generation() == 1; }, 2000));
		QVERIFY(QTest::qWaitFor([&]() { return client->sentRequestCount == requests + 16; }, 2000));
		QTest::qWait(50);
		QCOMPARE(client->sentRequestCount, requests + 16);
		QCOMPARE(directory.status(), RemoteObjectDirectory::Status::Ready);
		QVERIFY(sameObjects());
		QCOMPARE(removedObjects, 0);
	}

	void remoteUserGroupsFailClosed()
	{
		DummyDirectoryPlugin plugin(1, 1, 4);
		auto service = createService(plugin);
		const auto client = std::make_shared<TestBrokerClient>(service.get());

		RemoteUserGroupsBackend backend(QStringLiteral("LDAP"), client);
		QCOMPARE(backend.requiresSecrets(), false);

		const auto groups = backend.tryQueryGroupsOfUser(QStringLiteral("teacher"), false);
		QVERIFY(groups.has_value());
		QCOMPARE(groups->size(), 2);
		QCOMPARE(backend.userGroups(false).size(), 4);
		QCOMPARE(backend.userGroupSecurityIdentifier(QStringLiteral("abcd")), QStringLiteral("S-1-5-21-4"));

		// broker down: group memberships are never served from a cache
		client->available = false;
		QVERIFY(backend.tryQueryGroupsOfUser(QStringLiteral("teacher"), false).has_value() == false);
		QVERIFY(backend.groupsOfUser(QStringLiteral("teacher"), false).isEmpty());
		QVERIFY(backend.userGroupSecurityIdentifier(QStringLiteral("abcd")).isEmpty());

		// the UI listing is cached for 60 s
		QCOMPARE(backend.userGroups(false).size(), 4);
		backend.reloadConfiguration();
		QVERIFY(backend.userGroups(false).isEmpty());

		// invalid user names are not sent
		const auto requests = client->requestCount;
		client->available = true;
		QVERIFY(backend.tryQueryGroupsOfUser(QStringLiteral("a\tb"), false).has_value() == false);
		QVERIFY(backend.tryQueryGroupsOfUser(QString(), false).has_value() == false);
		QCOMPARE(client->requestCount, requests);
	}

	void featureAuthorization()
	{
		DirectoryBrokerFeaturePlugin plugin;
		TestServer server;
		QBuffer device;
		device.open(QBuffer::ReadWrite);
		QObject connection;
		const MessageContext context(&device, &connection);

		int forwarded = 0;
		plugin.setForwardFunction([&forwarded](const QString& command, const QVariantMap& arguments,
											   const DirectoryBrokerClient::ReplyHandler& replyHandler) {
			Q_UNUSED(arguments)
			++forwarded;
			replyHandler({777, command, {{Key::Groups, QStringList{QStringLiteral("g")}}, {Key::NextCursor, QString()}}});
		});
		qint64 now = 1000;
		plugin.setClock([&now]() { return now; });

		FeatureMessage message{DirectoryBrokerMessage::featureUid()};
		DirectoryBrokerMessage::toFeatureMessage(Request{11, QString(Command::UserGroupsGroupsOfUser), {{Key::Username, QStringLiteral("teacher")}}}, message);

		// access control not (yet) successful
		for (const auto state : {VncServerClient::AccessControlState::Init, VncServerClient::AccessControlState::Pending,
								 VncServerClient::AccessControlState::Waiting, VncServerClient::AccessControlState::Failed})
		{
			server.client.setAuthType(RfbVeyonAuth::KeyFile);
			server.client.setAccessControlState(state);
			QVERIFY(plugin.handleFeatureMessage(server, context, message));
		}

		// Token connections skip access control
		server.client.setAuthType(RfbVeyonAuth::Token);
		server.client.setAccessControlState(VncServerClient::AccessControlState::Successful);
		QVERIFY(plugin.handleFeatureMessage(server, context, message));

		server.client.setAuthType(RfbVeyonAuth::Invalid);
		QVERIFY(plugin.handleFeatureMessage(server, context, message));

		QCOMPARE(forwarded, 0);
		QCOMPARE(server.replies.size(), 6);
		for (const auto& reply : std::as_const(server.replies))
		{
			QCOMPARE(reply.errorCode(), QString(Error::Denied));
			QCOMPARE(reply.requestId, 11u);
		}

		// key file and logon connections that passed access control are forwarded
		server.replies.clear();
		for (const auto authType : {RfbVeyonAuth::KeyFile, RfbVeyonAuth::KeyFileBound, RfbVeyonAuth::Logon})
		{
			server.client.setAuthType(authType);
			QVERIFY(plugin.handleFeatureMessage(server, context, message));
		}
		QCOMPARE(forwarded, 3);
		QCOMPARE(server.replies.size(), 3);
		QVERIFY(server.replies.first().isError() == false);
		// the master's RequestId, not the one of the IPC request
		QCOMPARE(server.replies.first().requestId, 11u);
		QCOMPARE(server.replies.first().arguments.value(Key::Groups).toStringList(), QStringList{QStringLiteral("g")});

		// replies from the service (JSON numbers) pass the feature message encoding
		server.replies.clear();
		const auto host = DummyObjectDirectory::host(0, 1);
		plugin.setForwardFunction([&host, &forwarded](const QString& command, const QVariantMap& arguments,
													  const DirectoryBrokerClient::ReplyHandler& replyHandler) {
			Q_UNUSED(arguments)
			++forwarded;
			const Reply serviceReply{1, command, {{Key::Objects, QVariantList{DirectoryBrokerMessage::objectToVariant(host)}}, {Key::Generation, 3}}};
			const auto response = IpcMessage::decodeResponse(IpcMessage::encodeResponse(DirectoryBrokerMessage::toIpcResponse(5, serviceReply)));
			replyHandler(DirectoryBrokerMessage::fromIpcResponse(5, command, *response));
		});
		FeatureMessage update{DirectoryBrokerMessage::featureUid()};
		DirectoryBrokerMessage::toFeatureMessage(Request{20, QString(Command::DirectoryUpdate), {}}, update);
		QVERIFY(plugin.handleFeatureMessage(server, context, update));
		QCOMPARE(server.replies.size(), 1);
		QCOMPARE(server.replies.first().requestId, 20u);
		QCOMPARE(server.replies.first().arguments.value(Key::Generation).toInt(), 3);
		const auto receivedObject = DirectoryBrokerMessage::objectFromVariant(server.replies.first().arguments.value(Key::Objects).toList().value(0));
		QVERIFY(receivedObject.has_value());
		QVERIFY(receivedObject->exactMatch(host));
		QCOMPARE(forwarded, 4);

		// invalid requests are not forwarded
		server.replies.clear();
		FeatureMessage invalid{DirectoryBrokerMessage::featureUid()};
		DirectoryBrokerMessage::toFeatureMessage(Request{12, QString(Command::UserGroupsGroupsOfUser), {{Key::Username, longString(300)}}}, invalid);
		QVERIFY(plugin.handleFeatureMessage(server, context, invalid));
		FeatureMessage malformed{DirectoryBrokerMessage::featureUid()};
		malformed.addArgument(DirectoryBrokerMessage::Argument::RequestId, 13);
		QVERIFY(plugin.handleFeatureMessage(server, context, malformed));
		QCOMPARE(forwarded, 4);
		QCOMPARE(server.replies.size(), 2);
		QCOMPARE(server.replies.at(0).errorCode(), QString(Error::BadRequest));
		QCOMPARE(server.replies.at(1).errorCode(), QString(Error::BadRequest));

		// other features are not handled
		QVERIFY(plugin.handleFeatureMessage(server, context, FeatureMessage{Feature::Uid::createUuid()}) == false);
	}

	void featureForwardingLimits()
	{
		DirectoryBrokerFeaturePlugin plugin;
		TestServer server;
		server.client.setAuthType(RfbVeyonAuth::Logon);
		server.client.setAccessControlState(VncServerClient::AccessControlState::Successful);
		QBuffer device;
		device.open(QBuffer::ReadWrite);
		QObject firstConnection;
		QObject secondConnection;
		const MessageContext firstContext(&device, &firstConnection);
		const MessageContext secondContext(&device, &secondConnection);

		QList<DirectoryBrokerClient::ReplyHandler> pendingReplies;
		plugin.setForwardFunction([&pendingReplies](const QString& command, const QVariantMap& arguments,
													const DirectoryBrokerClient::ReplyHandler& replyHandler) {
			Q_UNUSED(command)
			Q_UNUSED(arguments)
			pendingReplies.append(replyHandler);
		});
		qint64 now = 1000;
		plugin.setClock([&now]() { return now; });

		FeatureMessage message{DirectoryBrokerMessage::featureUid()};
		DirectoryBrokerMessage::toFeatureMessage(Request{1, QString(Command::UserGroupsList), {}}, message);

		const auto completePendingReplies = [&pendingReplies]() {
			for (const auto& reply : std::as_const(pendingReplies))
			{
				reply({1, QString(Command::UserGroupsList), {{Key::Groups, QStringList{}}}});
			}
			pendingReplies.clear();
		};

		// per master connection and for all masters together (keeping one outstanding request of
		// the session free for the server's own access control queries)
		for (int index = 0; index < DirectoryBrokerLimits::MaximumOutstandingRequestsPerMaster + 1; ++index)
		{
			QVERIFY(plugin.handleFeatureMessage(server, firstContext, message));
		}
		QCOMPARE(pendingReplies.size(), DirectoryBrokerLimits::MaximumOutstandingRequestsPerMaster);
		for (int index = 0; index < DirectoryBrokerLimits::MaximumOutstandingRequestsPerMaster; ++index)
		{
			QVERIFY(plugin.handleFeatureMessage(server, secondContext, message));
		}
		QCOMPARE(pendingReplies.size(), DirectoryBrokerLimits::MaximumForwardedOutstandingRequests);
		QCOMPARE(server.replies.size(), 2);
		for (const auto& reply : std::as_const(server.replies))
		{
			QCOMPARE(reply.errorCode(), QString(Error::RateLimited));
		}

		completePendingReplies();
		server.replies.clear();

		const auto rateLimitedReplies = [&server]() {
			int count = 0;
			for (const auto& reply : std::as_const(server.replies))
			{
				count += reply.errorCode() == QString(Error::RateLimited) ? 1 : 0;
			}
			return count;
		};

		// request rate per master connection
		now += 1000;
		for (int index = 0; index < DirectoryBrokerLimits::MaximumRequestsPerSecondPerMaster + 1; ++index)
		{
			QVERIFY(plugin.handleFeatureMessage(server, firstContext, message));
			completePendingReplies();
		}
		QCOMPARE(rateLimitedReplies(), 1);
		server.replies.clear();

		// all masters together: the second connection gets the rest of the forwarded rate, then
		// the first one is refused by the global limit without consuming its own rate
		for (int index = 0; index < DirectoryBrokerLimits::MaximumRequestsPerSecondPerMaster; ++index)
		{
			QVERIFY(plugin.handleFeatureMessage(server, secondContext, message));
			completePendingReplies();
		}
		QCOMPARE(rateLimitedReplies(), DirectoryBrokerLimits::MaximumRequestsPerSecondPerMaster * 2 - DirectoryBrokerLimits::MaximumForwardedRequestsPerSecond);
		server.replies.clear();

		now += 600;
		for (int index = 0; index < DirectoryBrokerLimits::MaximumRequestsPerSecondPerMaster; ++index)
		{
			QVERIFY(plugin.handleFeatureMessage(server, firstContext, message));
			completePendingReplies();
		}
		QCOMPARE(rateLimitedReplies(), DirectoryBrokerLimits::MaximumRequestsPerSecondPerMaster);
		server.replies.clear();

		// once the global window has passed, the first connection's own rate is still available
		now += 500;
		for (int index = 0; index < DirectoryBrokerLimits::MaximumRequestsPerSecondPerMaster; ++index)
		{
			QVERIFY(plugin.handleFeatureMessage(server, firstContext, message));
			completePendingReplies();
		}
		QCOMPARE(rateLimitedReplies(), 0);
	}

	// forwarded requests are marked as such, a master can only continue its last few own cursors
	void featureCursorOwnership()
	{
		DirectoryBrokerFeaturePlugin plugin;
		TestServer server;
		server.client.setAuthType(RfbVeyonAuth::KeyFile);
		server.client.setAccessControlState(VncServerClient::AccessControlState::Successful);
		QBuffer device;
		device.open(QBuffer::ReadWrite);
		QObject firstConnection;
		QObject secondConnection;
		const MessageContext firstContext(&device, &firstConnection);
		const MessageContext secondContext(&device, &secondConnection);

		int nextCursor = 0;
		QList<QVariantMap> forwardedArguments;
		plugin.setForwardFunction([&](const QString& command, const QVariantMap& arguments,
									  const DirectoryBrokerClient::ReplyHandler& replyHandler) {
			forwardedArguments.append(arguments);
			replyHandler({1, command, {{Key::Groups, QStringList{}}, {Key::NextCursor, QStringLiteral("%1").arg(++nextCursor, 32, 10, QLatin1Char('0'))}}});
		});
		qint64 now = 1000;
		plugin.setClock([&now]() { return now; });

		const auto send = [&](const MessageContext& context, const QVariantMap& arguments) {
			now += 200;
			FeatureMessage message{DirectoryBrokerMessage::featureUid()};
			DirectoryBrokerMessage::toFeatureMessage(Request{1, QString(Command::UserGroupsList), arguments}, message);
			server.replies.clear();
			(void)plugin.handleFeatureMessage(server, context, message);
			return server.replies.value(0);
		};

		// a master cannot claim to be the session server
		const auto first = send(firstContext, {{Key::Forwarded, false}});
		QCOMPARE(forwardedArguments.last().value(Key::Forwarded).toBool(), true);
		const auto firstCursor = first.arguments.value(Key::NextCursor).toString();

		// other connections cannot use the cursor
		QCOMPARE(send(secondContext, {{Key::Cursor, firstCursor}}).errorCode(), QString(Error::BadRequest));
		QVERIFY(send(firstContext, {{Key::Cursor, firstCursor}}).isError() == false);

		// only the last MaximumCursorsPerMaster cursors of a connection are valid
		QStringList cursors;
		for (int index = 0; index < DirectoryBrokerLimits::MaximumCursorsPerMaster + 1; ++index)
		{
			cursors.append(send(firstContext, {}).arguments.value(Key::NextCursor).toString());
		}
		QCOMPARE(send(firstContext, {{Key::Cursor, cursors.first()}}).errorCode(), QString(Error::BadRequest));
		QVERIFY(send(firstContext, {{Key::Cursor, cursors.last()}}).isError() == false);
	}

	// the session server accepts far fewer requests than a view asks for when the locations arrive (04 §5)
	void remoteDirectoryManyLocations()
	{
		static constexpr auto LocationCount = 300;

		DummyDirectoryPlugin directoryPlugin(LocationCount, 2);
		// with the real clock, like the limits of the session server
		DirectoryBrokerService service([&directoryPlugin]() { return directoryPlugin.createObjectDirectory(nullptr); },
									   [&directoryPlugin]() { return &directoryPlugin; });
		TestBrokerClient serviceClient(&service);

		DirectoryBrokerFeaturePlugin featurePlugin;
		featurePlugin.setForwardFunction([&serviceClient](const QString& command, const QVariantMap& arguments,
														  const DirectoryBrokerClient::ReplyHandler& replyHandler) {
			serviceClient.requestAsync(command, arguments, replyHandler);
		});
		TestServer server;
		server.client.setAuthType(RfbVeyonAuth::Logon);
		server.client.setAccessControlState(VncServerClient::AccessControlState::Successful);

		const auto client = std::make_shared<QueuedBrokerClient>(featurePlugin, server);
		client->queue().setTransportState(DirectoryBrokerRequestQueue::TransportState::Ready);

		RemoteObjectDirectory directory(client, nullptr);
		directory.update();
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.childCount(directory.rootId()) == LocationCount; }, 5000));

		// like DirectoryFilterProxyModel does for all locations at once
		const auto locations = directory.objects(directory.rootObject());
		for (const auto& location : locations)
		{
			directory.fetchObjects(location);
		}
		QVERIFY(client->queue().queuedRequests() >= LocationCount - DirectoryBrokerRequestQueue::MaximumRequestsInFlight);

		QElapsedTimer timer;
		timer.start();
		const auto populatedLocations = [&directory]() {
			int count = 0;
			const auto currentLocations = directory.objects(directory.rootObject());
			for (const auto& location : currentLocations)
			{
				count += location.isPopulated() && directory.childCount(location.modelId()) == 2 ? 1 : 0;
			}
			return count;
		};
		// longer than the timeout of a single request
		QVERIFY(QTest::qWaitFor([&populatedLocations]() { return populatedLocations() == LocationCount; }, 120000));
		QVERIFY(timer.elapsed() > DirectoryBrokerLimits::RequestTimeout);

		// never more than the session server accepts
		QCOMPARE(client->rateLimitedReplyCount, 0);
		QCOMPARE(client->sentRequestCount, LocationCount + 1);
		QCOMPARE(client->queue().queuedRequests(), 0);
		QCOMPARE(client->queue().requestsInFlight(), 0);
	}

	void requestQueue()
	{
		DirectoryBrokerPendingRequests pendingRequests;
		QList<Request> sentRequests;
		DirectoryBrokerRequestQueue queue(pendingRequests, [&sentRequests](const Request& request) { sentRequests.append(request); },
										  QStringLiteral("no reply"));
		const auto complete = [&pendingRequests](const Reply& reply) {
			DirectoryBrokerClient::ReplyHandler handler;
			QVERIFY(pendingRequests.complete(reply, handler));
			handler(reply);
		};

		QList<Reply> replies;
		const auto enqueue = [&queue, &replies]() {
			queue.enqueue(QString(Command::UserGroupsList), {}, [&replies](const Reply& reply) { replies.append(reply); });
		};

		// nothing is sent before the transport is ready
		enqueue();
		enqueue();
		QTest::qWait(50);
		QVERIFY(sentRequests.isEmpty());
		QVERIFY(replies.isEmpty());

		// a failed transport fails the queued requests with its error
		queue.setTransportState(DirectoryBrokerRequestQueue::TransportState::Failed, QStringLiteral("access denied"));
		QCOMPARE(replies.size(), 2);
		QCOMPARE(replies.first().errorCode(), QString(Error::Unavailable));
		QCOMPARE(replies.first().errorMessage(), QStringLiteral("access denied"));
		enqueue();
		QVERIFY(replies.size() == 2);
		QVERIFY(QTest::qWaitFor([&replies]() { return replies.size() == 3; }, 1000));
		QVERIFY(sentRequests.isEmpty());
		replies.clear();

		// one after the other
		queue.setTransportState(DirectoryBrokerRequestQueue::TransportState::Ready);
		for (int index = 0; index < DirectoryBrokerRequestQueue::MaximumRequestsInFlight + 2; ++index)
		{
			enqueue();
		}
		QVERIFY(QTest::qWaitFor([&sentRequests]() { return sentRequests.size() == DirectoryBrokerRequestQueue::MaximumRequestsInFlight; }, 1000));
		QTest::qWait(50);
		QCOMPARE(sentRequests.size(), DirectoryBrokerRequestQueue::MaximumRequestsInFlight);
		QCOMPARE(queue.queuedRequests(), 2);

		// a request rejected for the rate is sent again instead of being failed
		QElapsedTimer timer;
		timer.start();
		complete(DirectoryBrokerMessage::error(sentRequests.first().requestId, Error::RateLimited));
		QVERIFY(replies.isEmpty());
		QVERIFY(QTest::qWaitFor([&sentRequests]() { return sentRequests.size() == DirectoryBrokerRequestQueue::MaximumRequestsInFlight + 1; }, 1000));
		QVERIFY(timer.elapsed() >= DirectoryBrokerRequestQueue::RateLimitRetryDelay - 10);
		QVERIFY(sentRequests.last().requestId != sentRequests.first().requestId);

		// replies are passed on and the next request is sent
		complete({sentRequests.last().requestId, QString(Command::UserGroupsList), {{Key::Groups, QStringList{}}}});
		QCOMPARE(replies.size(), 1);
		QVERIFY(replies.first().isError() == false);
		QCOMPARE(sentRequests.size(), DirectoryBrokerRequestQueue::MaximumRequestsInFlight + 2);

		// not more than the rate
		for (int index = 0; index < 2 * DirectoryBrokerRequestQueue::MaximumRequestsPerSecond; ++index)
		{
			enqueue();
		}
		timer.start();
		sentRequests.remove(0, sentRequests.size() - 1);
		while (queue.queuedRequests() > 0 || queue.requestsInFlight() > 0)
		{
			QVERIFY(QTest::qWaitFor([&sentRequests]() { return sentRequests.isEmpty() == false; }, 2000));
			const auto request = sentRequests.takeFirst();
			complete({request.requestId, QString(Command::UserGroupsList), {{Key::Groups, QStringList{}}}});
		}
		QVERIFY(timer.elapsed() >= 1900);
		QCOMPARE(replies.size(), 3 + 2 * DirectoryBrokerRequestQueue::MaximumRequestsPerSecond);

		// requests of a higher priority are sent first, also if the priority is raised later
		using Priority = DirectoryBrokerClient::Priority;
		const auto enqueueFor = [&queue, &replies](const QString& user, Priority priority) {
			queue.enqueue(QString(Command::UserGroupsGroupsOfUser), {{Key::Username, user}},
						  [&replies](const Reply& reply) { replies.append(reply); }, priority);
		};
		QVERIFY(sentRequests.isEmpty());
		enqueueFor(QStringLiteral("normal1"), Priority::Normal);
		enqueueFor(QStringLiteral("low1"), Priority::Low);
		enqueueFor(QStringLiteral("normal2"), Priority::Normal);
		enqueueFor(QStringLiteral("low2"), Priority::Low);
		enqueueFor(QStringLiteral("high1"), Priority::High);
		enqueueFor(QStringLiteral("high2"), Priority::High);
		queue.raisePriority(QString(Command::UserGroupsGroupsOfUser), {{Key::Username, QStringLiteral("low2")}}, Priority::High);
		queue.raisePriority(QString(Command::UserGroupsGroupsOfUser), {{Key::Username, QStringLiteral("high1")}}, Priority::High);
		queue.raisePriority(QString(Command::UserGroupsGroupsOfUser), {{Key::Username, QStringLiteral("unknown")}}, Priority::High);
		QStringList sendOrder;
		while (queue.queuedRequests() > 0 || queue.requestsInFlight() > 0)
		{
			QVERIFY(QTest::qWaitFor([&sentRequests]() { return sentRequests.isEmpty() == false; }, 2000));
			const auto request = sentRequests.takeFirst();
			sendOrder.append(request.arguments.value(Key::Username).toString());
			complete({request.requestId, QString(Command::UserGroupsGroupsOfUser), {{Key::Groups, QStringList{}}}});
		}
		QCOMPARE(sendOrder, (QStringList{QStringLiteral("high1"), QStringLiteral("high2"), QStringLiteral("low2"), QStringLiteral("normal1"), QStringLiteral("normal2"), QStringLiteral("low1")}));

		// a request which is rejected for the rate does not hold up requests of a higher priority
		enqueueFor(QStringLiteral("low"), Priority::Low);
		QVERIFY(QTest::qWaitFor([&sentRequests]() { return sentRequests.size() == 1; }, 2000));
		enqueueFor(QStringLiteral("normal"), Priority::Normal);
		enqueueFor(QStringLiteral("otherLow"), Priority::Low);
		complete(DirectoryBrokerMessage::error(sentRequests.takeFirst().requestId, Error::RateLimited));
		sendOrder.clear();
		while (queue.queuedRequests() > 0 || queue.requestsInFlight() > 0)
		{
			QVERIFY(QTest::qWaitFor([&sentRequests]() { return sentRequests.isEmpty() == false; }, 2000));
			const auto request = sentRequests.takeFirst();
			sendOrder.append(request.arguments.value(Key::Username).toString());
			complete({request.requestId, QString(Command::UserGroupsGroupsOfUser), {{Key::Groups, QStringList{}}}});
		}
		QCOMPARE(sendOrder, (QStringList{QStringLiteral("normal"), QStringLiteral("low"), QStringLiteral("otherLow")}));

		// requests wait for a lost transport again, and fail with it
		replies.clear();
		enqueue();
		enqueue();
		QVERIFY(QTest::qWaitFor([&sentRequests]() { return sentRequests.size() == DirectoryBrokerRequestQueue::MaximumRequestsInFlight; }, 2000));
		queue.setTransportState(DirectoryBrokerRequestQueue::TransportState::Connecting, QStringLiteral("no connection"));
		QTest::qWait(50);
		QVERIFY(replies.isEmpty());
		queue.setTransportState(DirectoryBrokerRequestQueue::TransportState::Failed, QStringLiteral("server not running"));
		QCOMPARE(replies.size(), 2 - DirectoryBrokerRequestQueue::MaximumRequestsInFlight);
		QCOMPARE(replies.first().errorMessage(), QStringLiteral("server not running"));
	}

	// a location must not stay empty because the broker was busy when its objects were requested
	void remoteDirectoryFetchRetry()
	{
		DummyDirectoryPlugin plugin(5, 3);
		auto service = createService(plugin);
		const auto client = std::make_shared<TestBrokerClient>(service.get());

		RemoteObjectDirectory directory(client, nullptr);
		// long enough to check the state before the objects are requested again, also on a busy machine
		directory.setFetchRetryDelay(500);
		directory.update();
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.childCount(directory.rootId()) == 5; }, 2000));
		const auto location = [&directory](int index) { return directory.objects(directory.rootObject()).at(index); };

		int failures = 0;
		int failedRequests = 0;
		QLatin1String errorCode = Error::RateLimited;
		client->intercept = [&](const QString& command) -> std::optional<Reply> {
			if (command == Command::DirectoryFetchObjects && failedRequests < failures)
			{
				++failedRequests;
				return DirectoryBrokerMessage::error(0, errorCode);
			}
			return {};
		};

		int locationIndex = 0;
		for (const auto transientError : {Error::RateLimited, Error::Timeout, Error::Unavailable})
		{
			// once the broker was busy: requested again, meanwhile not populated and not requested by views
			errorCode = transientError;
			failures = 1;
			failedRequests = 0;
			const auto requests = client->sentRequestCount;
			directory.fetchObjects(location(locationIndex));
			QVERIFY(QTest::qWaitFor([&failedRequests]() { return failedRequests == 1; }, 2000));
			QTest::qWait(1);
			directory.fetchObjects(location(locationIndex));
			QCOMPARE(client->sentRequestCount, requests + 1);
			QVERIFY(location(locationIndex).isPopulated() == false);
			QVERIFY(QTest::qWaitFor([&]() { return location(locationIndex).isPopulated(); }, 2000));
			QCOMPARE(directory.childCount(location(locationIndex).modelId()), 3);
			QCOMPARE(client->sentRequestCount, requests + 2);
			++locationIndex;
		}

		directory.setFetchRetryDelay(100);

		// busy for long: given up (after 100 + 200 + 400 + 800 + 1600 ms), the next update requests the objects again
		errorCode = Error::Timeout;
		failures = 1000;
		failedRequests = 0;
		directory.fetchObjects(location(3));
		QVERIFY(QTest::qWaitFor([&]() { return location(3).isPopulated(); }, 10000));
		QCOMPARE(failedRequests, 6);
		QCOMPARE(directory.childCount(location(3).modelId()), 0);
		QTest::qWait(300);
		QCOMPARE(failedRequests, 6);

		failures = 0;
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return directory.childCount(location(3).modelId()) == 3; }, 2000));

		// other errors are not repeated before the next update
		errorCode = Error::Denied;
		failures = 1;
		failedRequests = 0;
		directory.fetchObjects(location(4));
		QVERIFY(QTest::qWaitFor([&]() { return location(4).isPopulated(); }, 2000));
		QCOMPARE(directory.childCount(location(4).modelId()), 0);
		QTest::qWait(100);
		QCOMPARE(failedRequests, 1);
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return directory.childCount(location(4).modelId()) == 3; }, 2000));

		// without a failure the objects of the loaded locations are requested once with every update
		const auto requests = client->sentRequestCount;
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return client->sentRequestCount == requests + 1 + 5; }, 2000));
		QTest::qWait(100);
		QCOMPARE(client->sentRequestCount, requests + 1 + 5);
	}

	// computers added to or removed from a location in the directory are noticed: every update asks for
	// the objects of the locations loaded before, in place and behind all other requests
	void remoteDirectoryRefreshesLocations()
	{
		DummyDirectoryPlugin plugin(3, 2);
		auto service = createService(plugin);
		const auto client = std::make_shared<TestBrokerClient>(service.get());

		QList<DirectoryBrokerClient::Priority> fetchPriorities;
		client->requestSent = [&fetchPriorities](const QString& command, DirectoryBrokerClient::Priority priority) {
			if (command == Command::DirectoryFetchObjects)
			{
				fetchPriorities.append(priority);
			}
		};

		RemoteObjectDirectory directory(client, nullptr);
		directory.update();
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.status() == RemoteObjectDirectory::Status::Ready; }, 2000));
		const auto location = [&directory](int index) { return directory.objects(directory.rootObject()).at(index); };
		directory.fetchObjects(location(0));
		directory.fetchObjects(location(2));
		QVERIFY(QTest::qWaitFor([&]() { return location(0).isPopulated() && location(2).isPopulated(); }, 2000));
		QVERIFY(directory.hasPendingFetches() == false);
		QVERIFY(directory.isCompletelyLoaded() == false);
		QCOMPARE(fetchPriorities, (QList<DirectoryBrokerClient::Priority>{DirectoryBrokerClient::Priority::Normal, DirectoryBrokerClient::Priority::Normal}));
		fetchPriorities.clear();

		QSignalSpy objectsInserted(&directory, &ObjectDirectory::objectsInserted);
		QSignalSpy objectsRemoved(&directory, &ObjectDirectory::objectsRemoved);
		QSignalSpy fetchFinished(&directory, &RemoteObjectDirectory::fetchFinished);

		m_now += 60000;
		const auto requests = client->sentRequestCount;
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return fetchFinished.count() == 2; }, 2000));
		QTest::qWait(50);
		QCOMPARE(client->sentRequestCount, requests + 3);
		QCOMPARE(fetchPriorities, (QList<DirectoryBrokerClient::Priority>{DirectoryBrokerClient::Priority::Low, DirectoryBrokerClient::Priority::Low}));
		QVERIFY(location(1).isPopulated() == false);
		QCOMPARE(directory.childCount(location(0).modelId()), 2);
		QVERIFY(objectsInserted.isEmpty());
		QVERIFY(objectsRemoved.isEmpty());

		// a failed refresh keeps the objects and is not repeated before the next update
		client->intercept = [](const QString& command) -> std::optional<Reply> {
			if (command == Command::DirectoryFetchObjects)
			{
				return DirectoryBrokerMessage::error(0, Error::Timeout);
			}
			return {};
		};
		directory.setFetchRetryDelay(20);
		m_now += 60000;
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return fetchFinished.count() == 4; }, 2000));
		QTest::qWait(200);
		QCOMPARE(client->sentRequestCount, requests + 6);
		QVERIFY(directory.hasPendingFetches() == false);
		QVERIFY(location(0).isPopulated());
		QCOMPARE(directory.childCount(location(0).modelId()), 2);
		QVERIFY(objectsRemoved.isEmpty());
	}

	// a location is removed from the directory while its objects are about to be requested again
	void remoteDirectoryRemovedLocation()
	{
		DummyDirectoryPlugin plugin(2, 2);
		auto service = createService(plugin);
		const auto client = std::make_shared<TestBrokerClient>(service.get());

		RemoteObjectDirectory directory(client, nullptr);
		directory.setFetchRetryDelay(60000);
		directory.update();
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.status() == RemoteObjectDirectory::Status::Ready; }, 2000));
		QSignalSpy fetchFinished(&directory, &RemoteObjectDirectory::fetchFinished);

		auto locationRemoved = false;
		client->intercept = [&locationRemoved](const QString& command) -> std::optional<Reply> {
			if (command == Command::DirectoryFetchObjects)
			{
				return DirectoryBrokerMessage::error(0, Error::Timeout);
			}
			if (command == Command::DirectoryUpdate && locationRemoved)
			{
				return Reply{0, command, {{Key::Objects, QVariantList{DirectoryBrokerMessage::objectToVariant(DummyObjectDirectory::location(0))}}, {Key::Generation, 2}}};
			}
			return {};
		};

		directory.fetchObjects(directory.objects(directory.rootObject()).at(1));
		QVERIFY(QTest::qWaitFor([&]() { return fetchFinished.count() == 1; }, 2000));
		QVERIFY(directory.hasPendingFetches());

		// nothing is pending any more, and the users of the directory are told so
		locationRemoved = true;
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return directory.childCount(directory.rootId()) == 1; }, 2000));
		QVERIFY(directory.hasPendingFetches() == false);
		QVERIFY(directory.hasFailedFetches() == false);
		QCOMPARE(fetchFinished.count(), 2);
	}

	// the objects of a location the user is waiting for and the state of the directory are not
	// requested behind the objects of all other locations
	void remoteDirectoryPrioritizedRequests()
	{
		static constexpr auto LocationCount = 40;

		DummyDirectoryPlugin directoryPlugin(LocationCount, 2);
		DirectoryBrokerService service([&directoryPlugin]() { return directoryPlugin.createObjectDirectory(nullptr); },
									   [&directoryPlugin]() { return &directoryPlugin; });
		TestBrokerClient serviceClient(&service);

		DirectoryBrokerFeaturePlugin featurePlugin;
		featurePlugin.setForwardFunction([&serviceClient](const QString& command, const QVariantMap& arguments,
														  const DirectoryBrokerClient::ReplyHandler& replyHandler) {
			serviceClient.requestAsync(command, arguments, replyHandler);
		});
		TestServer server;
		server.client.setAuthType(RfbVeyonAuth::Logon);
		server.client.setAccessControlState(VncServerClient::AccessControlState::Successful);

		const auto client = std::make_shared<QueuedBrokerClient>(featurePlugin, server);
		client->queue().setTransportState(DirectoryBrokerRequestQueue::TransportState::Ready);

		RemoteObjectDirectory directory(client, nullptr);
		directory.update();
		QVERIFY(QTest::qWaitFor([&directory]() { return directory.childCount(directory.rootId()) == LocationCount; }, 5000));

		const auto locations = directory.objects(directory.rootObject());
		for (const auto& location : locations)
		{
			directory.fetchObjects(location);
		}
		const auto populatedLocations = [&directory]() {
			int count = 0;
			const auto currentLocations = directory.objects(directory.rootObject());
			for (const auto& location : currentLocations)
			{
				count += location.isPopulated() ? 1 : 0;
			}
			return count;
		};

		// the last location, twice (as views do), and one for which nothing has been requested yet is not affected
		directory.prioritizeFetch(locations.last().uid());
		directory.prioritizeFetch(locations.last().uid());
		directory.prioritizeFetch(QUuid::createUuid());
		directory.update();

		QVERIFY(QTest::qWaitFor([&]() { return directory.objects(directory.rootObject()).last().isPopulated(); }, 5000));
		QVERIFY2(populatedLocations() <= 3, QByteArray::number(populatedLocations()).constData());
		// first update, at most one request which had been sent before, the location, second update
		QVERIFY(QTest::qWaitFor([&]() { return client->sentCommands.count(QString(Command::DirectoryUpdate)) == 2; }, 5000));
		QVERIFY2(client->sentCommands.size() <= 4, client->sentCommands.join(QLatin1Char(' ')).toUtf8().constData());

		QVERIFY(QTest::qWaitFor([&]() { return populatedLocations() == LocationCount && directory.hasPendingFetches() == false; }, 30000));
		QVERIFY(directory.isCompletelyLoaded());
		QCOMPARE(client->rateLimitedReplyCount, 0);
	}
};


QTEST_GUILESS_MAIN(DirectoryBrokerTest)
#include "DirectoryBrokerTest.moc"
