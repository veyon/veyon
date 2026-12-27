// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// Runs VncConnection (and ComputerConnection for Veyon feature messages) against a scripted
// in-process RFB server that controls how the server messages are split into TCP segments. Covers
// the two ways libvncclient's input buffer (rfbClient::buffered) can break a connection:
// - messages which arrived together with an earlier message must be handled without waiting for
//   further data on the socket (otherwise they stall until the server sends something else)
// - a message which arrives in several segments must not be treated as a read timeout (WaitForMessage()
//   saying 1 for buffered data inside ReadFromRFBServer() made it give up after a few microseconds)

#include <QBuffer>
#include <QElapsedTimer>
#include <QMutex>
#include <QPointer>
#include <QSemaphore>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QtEndian>
#include <QtTest>

#include "ComputerConnection.h"
#include "FeatureMessage.h"
#include "VeyonCore.h"
#include "VncConnection.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <memory>
#include <rfb/rfbclient.h>

namespace {

// how long the scripted server waits before sending a message which makes every previously
// buffered message visible on the socket again; a stalled message is delayed by about this long
constexpr int FlushDelay = 2000;
// gap between the segments of a split message, far above libvncclient's own retry interval
// for a read in progress (100 ms) and far below its read timeout (30 s)
constexpr int SegmentGap = 300;
// latency above which a message counts as stalled; generous for wine and slow VMs
constexpr int MaximumLatency = 1000;

constexpr int FramebufferWidth = 64;
constexpr int FramebufferHeight = 64;

QMutex s_logMutex;
QStringList s_libvncLog;

void recordLibvncLog(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	std::array<char, 256> message{};
	std::vsnprintf(message.data(), message.size(), format, args); // Flawfinder: ignore
	va_end(args);

	QMutexLocker locker(&s_logMutex);
	s_libvncLog.append(QString::fromUtf8(message.data()).trimmed());
}

qint64 now()
{
	static const auto start = std::chrono::steady_clock::now();
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
}

QByteArray u16(quint16 value)
{
	QByteArray data(2, 0);
	qToBigEndian(value, data.data());
	return data;
}

QByteArray u32(quint32 value)
{
	QByteArray data(4, 0);
	qToBigEndian(value, data.data());
	return data;
}

QByteArray cutTextMessage(const QByteArray& text)
{
	return QByteArray(1, char(rfbServerCutText)) + QByteArray(3, 0) + u32(quint32(text.size())) + text;
}

// the pseudo rectangle announcing a new framebuffer size
QByteArray framebufferSizeMessage(int width, int height)
{
	return QByteArray(1, char(rfbFramebufferUpdate)) + QByteArray(1, 0) + u16(1) + u16(0) + u16(0) +
		u16(quint16(width)) + u16(quint16(height)) + u32(quint32(rfbEncodingNewFBSize));
}

// a raw encoded rectangle; the pixels only need the size the client expects
QByteArray framebufferUpdateMessage(int width, int height)
{
	return QByteArray(1, char(rfbFramebufferUpdate)) + QByteArray(1, 0) + u16(1) + u16(0) + u16(0) +
		u16(quint16(width)) + u16(quint16(height)) + u32(rfbEncodingRaw) +
		QByteArray(width * height * 4, char(0x55));
}

QByteArray featureMessage(int index, int payloadSize)
{
	QBuffer buffer;
	buffer.open(QBuffer::WriteOnly);
	FeatureMessage message(Feature::Uid(QStringLiteral("{4c4a2a33-59f3-49b0-9c42-5d6a8d3d6c1e}")));
	message.addArgument(0, index);
	message.addArgument(1, QByteArray(payloadSize, 'x'));
	message.sendAsRfbMessage(&buffer);
	return buffer.data();
}

struct Step
{
	int delay;
	QByteArray data;
};

// RFB 3.8 server without authentication, which ignores everything the client sends after the
// handshake and sends the given steps, each with its own write so that every step makes up its own
// TCP segment(s)
class ScriptedRfbServer
{
public:
	explicit ScriptedRfbServer(const QList<Step>& steps, QSize framebufferSize = {FramebufferWidth, FramebufferHeight}) :
		m_steps(steps),
		m_framebufferSize(framebufferSize)
	{
		m_thread.reset(QThread::create([this]() { run(); }));
		m_thread->start();
		m_ready.acquire();
	}

	~ScriptedRfbServer()
	{
		m_stop = true;
		m_thread->wait();
	}

	quint16 port() const
	{
		return m_port;
	}

	bool isScriptFinished() const
	{
		return m_scriptFinished;
	}

	qint64 sendTime(int step) const
	{
		QMutexLocker locker(&m_mutex);
		return m_sendTimes.value(step, -1);
	}

	int acceptedConnections() const
	{
		return m_acceptedConnections;
	}

private:
	static bool readExactly(QTcpSocket* socket, int size)
	{
		QByteArray data;
		QElapsedTimer timer;
		timer.start();
		while (data.size() < size && timer.elapsed() < 10000)
		{
			if (socket->bytesAvailable() == 0)
			{
				socket->waitForReadyRead(100);
			}
			data += socket->read(size - data.size());
		}
		return data.size() == size;
	}

	static void write(QTcpSocket* socket, const QByteArray& data)
	{
		socket->write(data);
		while (socket->bytesToWrite() > 0 && socket->state() == QTcpSocket::ConnectedState)
		{
			socket->waitForBytesWritten(1000);
		}
	}

	bool handshake(QTcpSocket* socket) const
	{
		write(socket, QByteArrayLiteral("RFB 003.008\n"));
		if (readExactly(socket, 12) == false)
		{
			return false;
		}
		write(socket, QByteArray(1, 1) + QByteArray(1, char(rfbNoAuth)));
		if (readExactly(socket, 1) == false)
		{
			return false;
		}
		write(socket, u32(rfbVncAuthOK));
		if (readExactly(socket, 1) == false) // ClientInit
		{
			return false;
		}

		const QByteArray pixelFormat = QByteArray(1, 32) + QByteArray(1, 24) + QByteArray(1, 0) + QByteArray(1, 1) +
			u16(255) + u16(255) + u16(255) + QByteArray(1, 16) + QByteArray(1, 8) + QByteArray(1, 0) +
			QByteArray(3, 0);
		const QByteArray name = QByteArrayLiteral("scripted");
		write(socket, u16(quint16(m_framebufferSize.width())) + u16(quint16(m_framebufferSize.height())) + pixelFormat + u32(quint32(name.size())) + name);
		return true;
	}

	void idle(QTcpServer& server, QTcpSocket* socket, int duration)
	{
		QElapsedTimer timer;
		timer.start();
		do
		{
			socket->waitForReadyRead(10);
			socket->readAll();
			// count (and keep) reconnection attempts after a connection loss
			if (server.hasPendingConnections() || server.waitForNewConnection(0))
			{
				while (auto other = server.nextPendingConnection())
				{
					other->setParent(&server);
					++m_acceptedConnections;
				}
			}
		} while (timer.elapsed() < duration && m_stop == false);
	}

	void run()
	{
		QTcpServer server;
		server.listen(QHostAddress::LocalHost, 0);
		m_port = server.serverPort();
		m_ready.release();

		QElapsedTimer timer;
		timer.start();
		while (server.waitForNewConnection(100) == false)
		{
			if (m_stop || timer.elapsed() > 10000)
			{
				return;
			}
		}
		std::unique_ptr<QTcpSocket> socket(server.nextPendingConnection());
		++m_acceptedConnections;
		socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);

		if (handshake(socket.get()) == false)
		{
			qWarning() << "RFB handshake with client failed";
			return;
		}

		// let the client send its initial requests
		idle(server, socket.get(), 300);

		for (int i = 0; i < m_steps.size() && m_stop == false; ++i)
		{
			idle(server, socket.get(), m_steps[i].delay);
			write(socket.get(), m_steps[i].data);
			QMutexLocker locker(&m_mutex);
			m_sendTimes[i] = now();
		}
		m_scriptFinished = true;

		while (m_stop == false)
		{
			idle(server, socket.get(), 100);
		}
	}

	const QList<Step> m_steps;
	const QSize m_framebufferSize;
	std::unique_ptr<QThread> m_thread;
	QSemaphore m_ready;
	std::atomic<quint16> m_port{0};
	std::atomic_bool m_stop{false};
	std::atomic_bool m_scriptFinished{false};
	std::atomic_int m_acceptedConnections{0};
	mutable QMutex m_mutex;
	QMap<int, qint64> m_sendTimes;
};

// records what a connection delivered and when, from the connection's thread
class ConnectionRecorder
{
public:
	void connect(VncConnection* connection)
	{
		QObject::connect(
			connection, &VncConnection::stateChanged, connection,
			[this, connection]() {
			const auto state = connection->state();
			if (state == VncConnection::State::Connected)
			{
				++m_connects;
			}
			else if (m_connects > 0 && m_tearingDown == false && m_lost == 0)
			{
				m_lost = 1;
				m_lossTime = now();
			}
		},
			Qt::DirectConnection);
		QObject::connect(
			connection, &VncConnection::gotCut, connection,
			[this](const QString& text) { record(text.left(16), text.size()); }, Qt::DirectConnection);
		QObject::connect(
			connection, &VncConnection::framebufferUpdateComplete, connection,
			[this]() { record(QStringLiteral("fbu"), 0); }, Qt::DirectConnection);
	}

	void record(const QString& key, int size)
	{
		QMutexLocker locker(&m_mutex);
		m_received[key] = now();
		m_sizes[key] = size;
	}

	qint64 receiveTime(const QString& key) const
	{
		QMutexLocker locker(&m_mutex);
		return m_received.value(key, -1);
	}

	int size(const QString& key) const
	{
		QMutexLocker locker(&m_mutex);
		return m_sizes.value(key, -1);
	}

	bool isConnected() const
	{
		return m_connects > 0;
	}

	qint64 lossTime() const
	{
		return m_lossTime;
	}

	bool connectionLost() const
	{
		return m_lost != 0;
	}

	void setTearingDown()
	{
		m_tearingDown = true;
	}

private:
	mutable QMutex m_mutex;
	QMap<QString, qint64> m_received;
	QMap<QString, int> m_sizes;
	std::atomic_int m_connects{0};
	std::atomic_int m_lost{0};
	std::atomic_bool m_tearingDown{false};
	std::atomic<qint64> m_lossTime{0};
};

QString lossReason()
{
	QMutexLocker locker(&s_logMutex);
	for (const auto& line : std::as_const(s_libvncLog))
	{
		if (line.contains(QLatin1String("timed out")) || line.contains(QLatin1String("closed")) ||
			line.contains(QLatin1String("read (")))
		{
			return line;
		}
	}
	return {};
}

} // namespace



class VncConnectionBufferedDataTest : public QObject
{
	Q_OBJECT
private:
	struct Expectation
	{
		QString key;
		int step; // step whose data completes the message
		int size;
	};

	// runs the script against a VncConnection and checks that every expected message arrives within
	// MaximumLatency and that the connection stays up
	void run(const QList<Step>& steps, const QList<Expectation>& expectations, bool computerConnection = false)
	{
		auto server = std::make_unique<ScriptedRfbServer>(steps);
		QVERIFY(server->port() > 0);

		ConnectionRecorder recorder;
		ComputerConnection* computer = nullptr;
		VncConnection* connection = nullptr;
		if (computerConnection)
		{
			computer = new ComputerConnection;
			connection = computer->vncConnection();
			QObject::connect(
				computer, &ComputerConnection::featureMessageReceived, computer,
				[&recorder](const FeatureMessage& message) {
				recorder.record(QStringLiteral("feature-%1").arg(message.argument(0).toInt()),
								int(message.argument(1).toByteArray().size()));
			},
				Qt::DirectConnection);
		}
		else
		{
			connection = new VncConnection;
		}
		recorder.connect(connection);
		connection->setHost(QStringLiteral("127.0.0.1"));
		connection->setPort(server->port());
		// the scripted server speaks plain RFB on its first connection only; TLS (with the plain
		// fallback reconnect) is VncClientTransportTest's business
		TlsClientPolicy plainPolicy;
		plainPolicy.mode = VeyonCore::TlsClientMode::Disabled;
		connection->setTlsClientPolicy(plainPolicy);
		connection->start();

		QTRY_VERIFY_WITH_TIMEOUT(recorder.isConnected(), 10000);
		QTRY_VERIFY_WITH_TIMEOUT(server->isScriptFinished(), 30000);
		// give a stalled message the chance to arrive late (after the last step) and a lost
		// connection the chance to be noticed
		QTest::qWait(FlushDelay / 2);

		QStringList report;
		bool allPromptly = true;
		for (const auto& expectation : expectations)
		{
			const auto received = recorder.receiveTime(expectation.key);
			const auto latency = received < 0 ? -1 : received - server->sendTime(expectation.step);
			report.append(QStringLiteral("%1=%2ms").arg(expectation.key).arg(latency));
			if (latency < 0 || latency > MaximumLatency ||
				(expectation.size >= 0 && recorder.size(expectation.key) != expectation.size))
			{
				allPromptly = false;
			}
		}

		const auto lost = recorder.connectionLost();
		QString lossDetails;
		if (lost)
		{
			// the last step the server sent before the connection was lost
			int step = 0;
			while (step + 1 < steps.size() && server->sendTime(step + 1) >= 0 &&
				   server->sendTime(step + 1) <= recorder.lossTime())
			{
				++step;
			}
			lossDetails = QStringLiteral("reason: \"%1\", %2 ms after step %3")
							  .arg(lossReason())
							  .arg(recorder.lossTime() - server->sendTime(step))
							  .arg(step);
		}
		qWarning().noquote() << "RESULT" << QTest::currentTestFunction() << "connectionLost=" << lost
							 << "accepted=" << server->acceptedConnections() << "latencies:" << report.join(QLatin1Char(' '))
							 << lossDetails;

		recorder.setTearingDown();
		// close all connections, so that a connection which is re-establishing after a loss does not wait
		// for a handshake which never comes
		server.reset();
		const QPointer<VncConnection> guard(connection);
		if (computer)
		{
			computer->stopAndDeleteLater();
		}
		else
		{
			connection->stopAndDeleteLater();
		}
		QTRY_VERIFY_WITH_TIMEOUT(guard.isNull(), 15000);

		QVERIFY2(lost == false, qUtf8Printable(QStringLiteral("connection lost: %1").arg(lossReason())));
		QVERIFY2(allPromptly, qUtf8Printable(report.join(QLatin1Char(' '))));
	}

private Q_SLOTS:
	void initTestCase()
	{
		new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::Master,
					  QStringLiteral("VncConnectionBufferedDataTest"), VeyonCore::minimalInitialization());
	}

	void init()
	{
		rfbClientLog = recordLibvncLog;
		rfbClientErr = recordLibvncLog;
		QMutexLocker locker(&s_logMutex);
		s_libvncLog.clear();
	}

	// several complete messages in one segment: all but the first end up in libvncclient's buffer
	void messagesInOneSegment()
	{
		run({{0, cutTextMessage("burst-1") + cutTextMessage("burst-2") + cutTextMessage("burst-3")},
			 {FlushDelay, cutTextMessage("flush")}},
			{{QStringLiteral("burst-1"), 0, 7}, {QStringLiteral("burst-2"), 0, 7}, {QStringLiteral("burst-3"), 0, 7}});
	}

	// one message in three segments: the second one is read while the read of the message body is
	// in progress and has to wait for the third one
	void messageSplitAcrossSegments()
	{
		const auto text = QByteArray(2000, 's').replace(0, 5, "split");
		const auto message = cutTextMessage(text);
		run({{0, message.left(8)}, {SegmentGap, message.mid(8, 500)}, {SegmentGap, message.mid(8 + 500)}},
			{{QStringLiteral("split") + QString(11, QLatin1Char('s')), 2, int(text.size())}});
	}

	// a framebuffer update which is split as above, followed by a message within the last segment
	void framebufferUpdateSplitAcrossSegments()
	{
		// 32×16 pixels: 2 KB of pixel data, read through the internal buffer
		const auto update = framebufferUpdateMessage(32, 16);
		run({{0, update.left(16)}, {SegmentGap, update.mid(16, 1000)}, {SegmentGap, update.mid(16 + 1000) + cutTextMessage("after-fbu")}, {FlushDelay, cutTextMessage("flush")}},
			{{QStringLiteral("fbu"), 2, -1}, {QStringLiteral("after-fbu"), 2, 9}});
	}

	// a framebuffer update larger than libvncclient's internal buffer followed by small messages in
	// the same segment
	void largeFramebufferUpdateFollowedBySmallMessages()
	{
		run({{0, framebufferUpdateMessage(FramebufferWidth, FramebufferHeight) + cutTextMessage("small-1") + cutTextMessage("small-2")},
			 {FlushDelay, cutTextMessage("flush")}},
			{{QStringLiteral("fbu"), 0, -1}, {QStringLiteral("small-1"), 0, 7}, {QStringLiteral("small-2"), 0, 7}});
	}

	// Veyon feature messages, which ComputerConnection reads through SocketDevice and ReadFromRFBServer()
	void featureMessagesInOneSegment()
	{
		run({{0, featureMessage(1, 100) + featureMessage(2, 100) + featureMessage(3, 100)},
			 {FlushDelay, cutTextMessage("flush")}},
			{{QStringLiteral("feature-1"), 0, 100}, {QStringLiteral("feature-2"), 0, 100}, {QStringLiteral("feature-3"), 0, 100}},
			true);
	}

	void featureMessageSplitAcrossSegments()
	{
		const auto message = featureMessage(4, 4000);
		run({{0, message.left(5)}, {SegmentGap, message.mid(5, 1000)}, {SegmentGap, message.mid(5 + 1000)}},
			{{QStringLiteral("feature-4"), 2, 4000}}, true);
	}

	// a server announcing a framebuffer the master can't or shouldn't allocate (up to 65535x65535,
	// 16 GiB) is refused instead of ending the process with an allocation failure
	void unsupportedInitialFramebufferSize_data()
	{
		QTest::addColumn<QSize>("size");

		QTest::newRow("maximum") << QSize(65535, 65535);
		QTest::newRow("too wide") << QSize(16385, 16);
		QTest::newRow("too many pixels") << QSize(16384, 16384);
	}

	void unsupportedInitialFramebufferSize()
	{
		QFETCH(QSize, size);

		auto server = std::make_unique<ScriptedRfbServer>(QList<Step>{}, size);
		ConnectionRecorder recorder;
		auto connection = new VncConnection;
		recorder.connect(connection);
		connection->setHost(QStringLiteral("127.0.0.1"));
		connection->setPort(server->port());
		TlsClientPolicy plainPolicy;
		plainPolicy.mode = VeyonCore::TlsClientMode::Disabled;
		connection->setTlsClientPolicy(plainPolicy);
		connection->start();

		QTRY_COMPARE_WITH_TIMEOUT(connection->state(), VncConnection::State::ConnectionFailed, 10000);
		QVERIFY(recorder.isConnected() == false);
		QVERIFY(connection->image().isNull());

		recorder.setTearingDown();
		server.reset();
		const QPointer<VncConnection> guard(connection);
		connection->stopAndDeleteLater();
		QTRY_VERIFY_WITH_TIMEOUT(guard.isNull(), 15000);
	}

	// the same for a size change of an established connection
	void unsupportedFramebufferSizeChange()
	{
		auto server = std::make_unique<ScriptedRfbServer>(
			QList<Step>{{0, framebufferSizeMessage(32, 32)}, {300, framebufferSizeMessage(65535, 65535)}});
		ConnectionRecorder recorder;
		auto connection = new VncConnection;
		recorder.connect(connection);
		connection->setHost(QStringLiteral("127.0.0.1"));
		connection->setPort(server->port());
		TlsClientPolicy plainPolicy;
		plainPolicy.mode = VeyonCore::TlsClientMode::Disabled;
		connection->setTlsClientPolicy(plainPolicy);
		connection->start();

		QTRY_VERIFY_WITH_TIMEOUT(recorder.isConnected(), 10000);
		// the supported size change is applied, the unsupported one ends the connection
		QTRY_COMPARE_WITH_TIMEOUT(connection->image().size(), QSize(32, 32), 10000);
		QTRY_VERIFY_WITH_TIMEOUT(recorder.connectionLost(), 10000);
		QCOMPARE(connection->image().size(), QSize(32, 32));

		recorder.setTearingDown();
		server.reset();
		const QPointer<VncConnection> guard(connection);
		connection->stopAndDeleteLater();
		QTRY_VERIFY_WITH_TIMEOUT(guard.isNull(), 15000);
	}
};


QTEST_GUILESS_MAIN(VncConnectionBufferedDataTest)
#include "VncConnectionBufferedDataTest.moc"
