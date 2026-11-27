// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QProcess>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest>

#include "OsXNetworkFunctions.h"
#include "OsXNetworkNative.h"
#include "VeyonCore.h"

#include <arpa/inet.h>
#include <array>
#include <cmath>
#include <cstring>
#include <ifaddrs.h>
#include <memory>
#include <net/if.h>
#include <net/if_media.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

QString runTool(const QString& program, const QStringList& arguments)
{
	QProcess process;
	process.start(program, arguments);
	process.waitForFinished(10000);
	return QString::fromUtf8(process.readAllStandardOutput());
}

int socketOption(int fd, int level, int name)
{
	int value = -1;
	socklen_t size = sizeof(value);
	return getsockopt(fd, level, name, &value, &size) == 0 ? value : -1;
}

}

class OsXNetworkFunctionsTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void pingLoopback()
	{
		OsXNetworkFunctions network;
		QCOMPARE(network.ping(QStringLiteral("127.0.0.1")), PlatformNetworkFunctions::PingResult::ReplyReceived);
		QCOMPARE(network.ping(QStringLiteral("::1")), PlatformNetworkFunctions::PingResult::ReplyReceived);
		QCOMPARE(network.ping(QStringLiteral("localhost")), PlatformNetworkFunctions::PingResult::ReplyReceived);
	}

	void pingDefaultGateway()
	{
		const auto routeOutput = runTool(QStringLiteral("/sbin/route"), {QStringLiteral("-n"), QStringLiteral("get"), QStringLiteral("default")});
		const auto match = QRegularExpression(QStringLiteral("gateway: (\\S+)")).match(routeOutput);
		if (match.hasMatch() == false)
		{
			QSKIP("no default gateway");
		}

		OsXNetworkFunctions network;
		QCOMPARE(network.ping(match.captured(1)), PlatformNetworkFunctions::PingResult::ReplyReceived);
	}

	void pingUnroutableTimesOut()
	{
		OsXNetworkFunctions network;
		QElapsedTimer timer;
		timer.start();
		// TEST-NET-1 (RFC 5737) is never answered
		QCOMPARE(network.ping(QStringLiteral("192.0.2.1")), PlatformNetworkFunctions::PingResult::TimedOut);
		QVERIFY2(timer.elapsed() < PlatformNetworkFunctions::PingTimeout + 1000, qPrintable(QString::number(timer.elapsed())));
	}

	void pingUnresolvableName()
	{
		OsXNetworkFunctions network;
		QCOMPARE(network.ping(QStringLiteral("no-such-host.invalid")), PlatformNetworkFunctions::PingResult::NameResolutionFailed);
		QCOMPARE(network.ping(QString()), PlatformNetworkFunctions::PingResult::NameResolutionFailed);
	}

	void pingFromWorkerThreads()
	{
		OsXNetworkFunctions network;
		std::array<PlatformNetworkFunctions::PingResult, 4> results{};
		std::vector<std::thread> threads;
		for (size_t i = 0; i < results.size(); ++i)
		{
			threads.emplace_back([&network, &results, i]() {
				results[i] = network.ping(i % 2 ? QStringLiteral("127.0.0.1") : QStringLiteral("::1"));
			});
		}
		for (auto& thread : threads)
		{
			thread.join();
		}
		for (const auto result : results)
		{
			QCOMPARE(result, PlatformNetworkFunctions::PingResult::ReplyReceived);
		}
	}

	// Regression test for echo replies of other processes being accepted: macOS delivers every echo
	// reply to every ICMP datagram socket and does not rewrite the identifier, so a process pinging a
	// live host used to make a dead host look alive in another process (the old code used identifier
	// 0, a per-process sequence counter starting at 1 and a constant payload and did not check the
	// source). Every process is fresh (sequence 1) and pairs of live and dead pingers run at once.
	// The loopback address does not leak to other sockets, so the real default gateway is used.
	void pingIgnoresRepliesOfOtherProcesses()
	{
		const auto routeOutput = runTool(QStringLiteral("/sbin/route"), {QStringLiteral("-n"), QStringLiteral("get"), QStringLiteral("default")});
		const auto match = QRegularExpression(QStringLiteral("gateway: (\\S+)")).match(routeOutput);
		if (match.hasMatch() == false)
		{
			QSKIP("no default gateway");
		}

		constexpr int pairs = 10;
		std::vector<std::unique_ptr<QProcess>> liveProcesses;
		std::vector<std::unique_ptr<QProcess>> deadProcesses;
		for (int i = 0; i < pairs; ++i)
		{
			for (const auto& [processes, host] : {std::make_pair(&deadProcesses, QStringLiteral("192.0.2.1")), // TEST-NET-1 (RFC 5737) never answers
												  std::make_pair(&liveProcesses, match.captured(1))})
			{
				processes->push_back(std::make_unique<QProcess>());
				processes->back()->start(QCoreApplication::applicationFilePath(), {QStringLiteral("--ping-once"), host});
			}
		}

		const int timedOut = int(PlatformNetworkFunctions::PingResult::TimedOut);
		const int replyReceived = int(PlatformNetworkFunctions::PingResult::ReplyReceived);
		for (int i = 0; i < pairs; ++i)
		{
			QVERIFY(deadProcesses[i]->waitForFinished(20000));
			QVERIFY(liveProcesses[i]->waitForFinished(20000));
			QCOMPARE(liveProcesses[i]->exitCode(), replyReceived);
			QCOMPARE(deadProcesses[i]->exitCode(), timedOut);
		}
	}

	void pingScopelessLinkLocalIsUnreachable()
	{
		// the kernel refuses to send to fe80::/10 without a scope id (EHOSTUNREACH); the host can not
		// answer, which is reported at once as TimedOut
		OsXNetworkFunctions network;
		QElapsedTimer timer;
		timer.start();
		QCOMPARE(network.ping(QStringLiteral("fe80::1")), PlatformNetworkFunctions::PingResult::TimedOut);
		QVERIFY(timer.elapsed() < 500);
	}

	void pingOwnScopedLinkLocalAddress()
	{
		ifaddrs* interfaces = nullptr;
		QVERIFY(getifaddrs(&interfaces) == 0);
		QString address;
		for (auto entry = interfaces; entry != nullptr && address.isEmpty(); entry = entry->ifa_next)
		{
			if (entry->ifa_addr && entry->ifa_addr->sa_family == AF_INET6 &&
				std::strncmp(entry->ifa_name, "en", 2) == 0 &&
				IN6_IS_ADDR_LINKLOCAL(&reinterpret_cast<sockaddr_in6*>(entry->ifa_addr)->sin6_addr))
			{
				char text[INET6_ADDRSTRLEN] = {};
				inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6*>(entry->ifa_addr)->sin6_addr, text, sizeof(text));
				// the kernel embeds the scope in the address (fe80:b::...), the textual form needs it as %name
				auto parts = QString::fromLatin1(text);
				parts.replace(QRegularExpression(QStringLiteral("^fe80:[0-9a-f]+::")), QStringLiteral("fe80::"));
				address = parts + QLatin1Char('%') + QString::fromLatin1(entry->ifa_name);
			}
		}
		freeifaddrs(interfaces);
		if (address.isEmpty())
		{
			QSKIP("no link-local IPv6 address");
		}

		qInfo() << "pinging" << address;
		OsXNetworkFunctions network;
		QCOMPARE(network.ping(address), PlatformNetworkFunctions::PingResult::ReplyReceived);
	}

	void keepaliveOptions()
	{
		QTcpServer server;
		QVERIFY(server.listen(QHostAddress::LocalHost));
		QTcpSocket client;
		client.connectToHost(QHostAddress::LocalHost, server.serverPort());
		QVERIFY(client.waitForConnected(3000));
		const auto fd = int(client.socketDescriptor());
		QVERIFY(fd >= 0);

		OsXNetworkFunctions network;

		// idle 7s, interval 3s, 4 probes passed in milliseconds
		QVERIFY(network.configureSocketKeepalive(PlatformNetworkFunctions::Socket(fd), true, 7000, 3000, 4));
		QCOMPARE(socketOption(fd, SOL_SOCKET, SO_KEEPALIVE) != 0, true);
		QCOMPARE(socketOption(fd, IPPROTO_TCP, TCP_KEEPALIVE), 7);
		QCOMPARE(socketOption(fd, IPPROTO_TCP, TCP_KEEPINTVL), 3);
		QCOMPARE(socketOption(fd, IPPROTO_TCP, TCP_KEEPCNT), 4);

		// sub-second values are rounded up to one second
		QVERIFY(network.configureSocketKeepalive(PlatformNetworkFunctions::Socket(fd), true, 100, 200, 2));
		QCOMPARE(socketOption(fd, IPPROTO_TCP, TCP_KEEPALIVE), 1);
		QCOMPARE(socketOption(fd, IPPROTO_TCP, TCP_KEEPINTVL), 1);
		QCOMPARE(socketOption(fd, IPPROTO_TCP, TCP_KEEPCNT), 2);

		QVERIFY(network.configureSocketKeepalive(PlatformNetworkFunctions::Socket(fd), false, 7000, 3000, 4));
		QCOMPARE(socketOption(fd, SOL_SOCKET, SO_KEEPALIVE), 0);

		// invalid descriptor
		QVERIFY(network.configureSocketKeepalive(PlatformNetworkFunctions::Socket(9999), true, 1000, 1000, 1) == false);
	}

	void defaultRouteInterface()
	{
		const auto routeOutput = runTool(QStringLiteral("/sbin/route"), {QStringLiteral("-n"), QStringLiteral("get"), QStringLiteral("default")});
		const auto routeMatch = QRegularExpression(QStringLiteral("interface: (\\S+)")).match(routeOutput);
		if (routeMatch.hasMatch() == false)
		{
			QSKIP("no default route");
		}

		const auto nwiOutput = runTool(QStringLiteral("/usr/sbin/scutil"), {QStringLiteral("--nwi")});
		const auto nwiMatch = QRegularExpression(QStringLiteral("IPv4 network interface information\\s+(\\S+) :")).match(nwiOutput);

		OsXNetworkFunctions network;
		const auto networkInterface = network.defaultRouteNetworkInterface();
		QVERIFY(networkInterface.isValid());
		QCOMPARE(networkInterface.name(), routeMatch.captured(1));
		if (nwiMatch.hasMatch())
		{
			QCOMPARE(networkInterface.name(), nwiMatch.captured(1));
		}
	}

	void primaryInterfaceFallback()
	{
		// the SystemConfiguration fallback of defaultRouteNetworkInterface() against scutil
		for (const auto& entity : {std::make_pair(AF_INET, QStringLiteral("IPv4")), std::make_pair(AF_INET6, QStringLiteral("IPv6"))})
		{
			QProcess scutil;
			scutil.start(QStringLiteral("/usr/sbin/scutil"));
			scutil.write(QStringLiteral("show State:/Network/Global/%1\n").arg(entity.second).toUtf8());
			scutil.closeWriteChannel();
			scutil.waitForFinished(10000);
			const auto match = QRegularExpression(QStringLiteral("PrimaryInterface : (\\S+)")).match(QString::fromUtf8(scutil.readAllStandardOutput()));
			const auto expected = match.hasMatch() ? match.captured(1) : QString();
			qInfo() << entity.second << "PrimaryInterface (scutil):" << expected;
			QCOMPARE(OsXNetworkNative::primaryInterfaceName(entity.first), expected);
		}
	}

	void speedFromMediaLogicOnly()
	{
		// logic-only proof with synthetic ifm_active values (no wired link is available here)
		const auto speed = [](int subtype, int options = 0) {
			return OsXNetworkFunctions::speedFromEthernetMedia(IFM_ETHER | subtype | options);
		};
		QCOMPARE(speed(IFM_10_T), 10);
		QCOMPARE(speed(IFM_10_T, IFM_FDX), 10);
		QCOMPARE(speed(IFM_100_TX, IFM_FDX | IFM_FLOW), 100);
		QCOMPARE(speed(IFM_100_FX), 100);
		QCOMPARE(speed(IFM_100_T4), 100);
		QCOMPARE(speed(IFM_100_VG), 100);
		QCOMPARE(speed(IFM_100_T2), 100);
		QCOMPARE(speed(IFM_1000_SX), 1000);
		QCOMPARE(speed(IFM_1000_LX), 1000);
		QCOMPARE(speed(IFM_1000_CX), 1000);
		QCOMPARE(speed(IFM_1000_T, IFM_FDX), 1000);
		QCOMPARE(speed(IFM_1000_KX), 1000);
		QCOMPARE(speed(IFM_2500_T), 2500);
		QCOMPARE(speed(IFM_5000_T), 5000);
		QCOMPARE(speed(IFM_10G_T), 10000);
		QCOMPARE(speed(IFM_10G_SR), 10000);
		QCOMPARE(speed(IFM_10G_KR), 10000);
		QCOMPARE(speed(IFM_20G_KR2), 20000);
		QCOMPARE(speed(IFM_AUTO), 0);
		QCOMPARE(speed(IFM_NONE), 0);
		QCOMPARE(speed(IFM_OTHER), 0);
		QCOMPARE(OsXNetworkFunctions::speedFromEthernetMedia(IFM_IEEE80211 | IFM_10_T), 0);
		QCOMPARE(OsXNetworkFunctions::speedFromEthernetMedia(0), 0);
	}

	void interfaceSpeed()
	{
		OsXNetworkFunctions network;
		QCOMPARE(network.networkInterfaceSpeedInMBitPerSecond(QNetworkInterface()), 0);
		QCOMPARE(network.networkInterfaceSpeedInMBitPerSecond(QNetworkInterface::interfaceFromName(QStringLiteral("lo0"))), 0);
		QCOMPARE(network.networkInterfaceSpeedInMBitPerSecond(QNetworkInterface::interfaceFromName(QStringLiteral("no-such-if0"))), 0);

		// every Ethernet-type interface which ifconfig reports as "status: inactive" has no speed
		int inactiveChecked = 0;
		int wifiChecked = 0;
		const int mediaSocket = ::socket(AF_INET, SOCK_DGRAM, 0);
		for (const auto& networkInterface : QNetworkInterface::allInterfaces())
		{
			ifmediareq mediaRequest{};
			std::strncpy(mediaRequest.ifm_name, networkInterface.name().toUtf8().constData(), sizeof(mediaRequest.ifm_name) - 1);
			if (ioctl(mediaSocket, SIOCGIFMEDIA, &mediaRequest) != 0)
			{
				continue;
			}

			const auto ifconfig = runTool(QStringLiteral("/sbin/ifconfig"), {networkInterface.name()});
			const auto speed = network.networkInterfaceSpeedInMBitPerSecond(networkInterface);
			if ((mediaRequest.ifm_active & IFM_NMASK) == IFM_ETHER && ifconfig.contains(QStringLiteral("status: inactive")))
			{
				QVERIFY2(speed == 0, qPrintable(networkInterface.name()));
				++inactiveChecked;
			}
			else if ((mediaRequest.ifm_active & IFM_NMASK) == IFM_IEEE80211)
			{
				++wifiChecked;
				if (ifconfig.contains(QStringLiteral("status: active")) == false ||
					OsXNetworkNative::wifiTransmitRateInMBitPerSecond(networkInterface.name()) == 0)
				{
					// no link or not a CoreWLAN interface (e.g. awdl0) or not associated: no speed, no
					// fall back to the maximum PHY rate in ifi_baudrate
					QCOMPARE(speed, 0);
				}
				else
				{
					// CoreWLAN and system_profiler report the current rate, which changes between two reads:
					// accept if any of a few re-reads agrees within 25 %
					bool agreed = false;
					QString seen;
					for (int attempt = 0; attempt < 5 && agreed == false; ++attempt)
					{
						const auto profiler = runTool(QStringLiteral("/usr/sbin/system_profiler"), {QStringLiteral("SPAirPortDataType")});
						const auto rateMatch = QRegularExpression(QStringLiteral("Transmit Rate: (\\d+)")).match(profiler);
						const auto current = network.networkInterfaceSpeedInMBitPerSecond(networkInterface);
						const auto direct = OsXNetworkNative::wifiTransmitRateInMBitPerSecond(networkInterface.name());
						if (rateMatch.hasMatch() == false)
						{
							continue;
						}
						const auto reference = rateMatch.captured(1).toInt();
						seen += QStringLiteral(" [%1/%2/%3]").arg(current).arg(direct).arg(reference);
						agreed = reference > 0 && current > 0 && std::abs(current - reference) <= reference / 4 && std::abs(current - direct) <= direct / 4;
					}
					qInfo().noquote() << networkInterface.name() << "speed/CoreWLAN/system_profiler:" << seen;
					QVERIFY2(agreed, qPrintable(seen));
				}
			}
		}
		::close(mediaSocket);
		qInfo() << "inactive Ethernet-type interfaces checked:" << inactiveChecked << "Wi-Fi interfaces checked:" << wifiChecked;
		QVERIFY(inactiveChecked > 0);
	}

	void firewallParsers()
	{
		using State = OsXNetworkFunctions::FirewallApplicationState;

		// real output of "socketfilterfw --getglobalstate" captured on this machine (firewall off)
		QCOMPARE(OsXNetworkFunctions::parseFirewallGlobalState(QStringLiteral("Firewall is disabled. (State = 0)\n")), 0);
		// documented wording of the other states, not captured here
		QCOMPARE(OsXNetworkFunctions::parseFirewallGlobalState(QStringLiteral("Firewall is enabled. (State = 1)\n")), 1);
		QCOMPARE(OsXNetworkFunctions::parseFirewallGlobalState(QStringLiteral("Firewall is set to block all non-essential incoming connections (State = 2)")), 2);
		QCOMPARE(OsXNetworkFunctions::parseFirewallGlobalState(QString()), -1);
		QCOMPARE(OsXNetworkFunctions::parseFirewallGlobalState(QStringLiteral("garbage")), -1);

		// real output of "socketfilterfw --listapps" captured on this machine (note the trailing blanks)
		const auto listApps = QStringLiteral(
			"Total number of apps = 3 \n\n"
			"1 : /usr/libexec/remoted \n"
			"             (Allow incoming connections)\n"
			"2 : /usr/bin/python3 \n"
			"             (Allow incoming connections)\n"
			"3 : /usr/sbin/smbd \n"
			"             (Allow incoming connections)\n");
		QCOMPARE(OsXNetworkFunctions::parseFirewallApplicationState(listApps, QStringLiteral("/usr/sbin/smbd")), State::Allowed);
		QCOMPARE(OsXNetworkFunctions::parseFirewallApplicationState(listApps, QStringLiteral("/usr/libexec/remoted")), State::Allowed);
		// exact match only, no substring or prefix matches
		QCOMPARE(OsXNetworkFunctions::parseFirewallApplicationState(listApps, QStringLiteral("/usr/bin")), State::NotListed);
		QCOMPARE(OsXNetworkFunctions::parseFirewallApplicationState(listApps, QStringLiteral("/usr/bin/python")), State::NotListed);
		QCOMPARE(OsXNetworkFunctions::parseFirewallApplicationState(listApps, QStringLiteral("/bin/ls")), State::NotListed);
		QCOMPARE(OsXNetworkFunctions::parseFirewallApplicationState(QString(), QStringLiteral("/bin/ls")), State::NotListed);

		// any wording other than "(Allow incoming connections)" counts as not allowed (documented wording
		// of a blocked entry is "(Block incoming connections)", not captured here)
		const auto blocked = QStringLiteral("1 : /Applications/My App.app/Contents/MacOS/app \n             (Block incoming connections)\n");
		QCOMPARE(OsXNetworkFunctions::parseFirewallApplicationState(blocked, QStringLiteral("/Applications/My App.app/Contents/MacOS/app")), State::NotAllowed);
	}

	void firewallException()
	{
		const auto state = runTool(QStringLiteral("/usr/libexec/ApplicationFirewall/socketfilterfw"), {QStringLiteral("--getglobalstate")});
		qInfo().noquote() << state.trimmed() << "euid" << geteuid();

		OsXNetworkFunctions network;
		if (OsXNetworkFunctions::parseFirewallGlobalState(state) == 0)
		{
			// firewall disabled: nothing to do, must succeed in both directions
			QVERIFY(network.configureFirewallException(QStringLiteral("/bin/ls"), QStringLiteral("test"), true));
			QVERIFY(network.configureFirewallException(QStringLiteral("/bin/ls"), QStringLiteral("test"), false));
		}
		else if (geteuid() != 0)
		{
			// firewall on, not root: only an already existing state can be reported as success
			QVERIFY(network.configureFirewallException(QStringLiteral("/nonexistent/veyon-test"), QStringLiteral("test"), false));
			QVERIFY(network.configureFirewallException(QStringLiteral("/nonexistent/veyon-test"), QStringLiteral("test"), true) == false);

			// an application which root allowed before (see below) is reported as configured
			const auto allowedApplication = qEnvironmentVariable("VEYON_TEST_FIREWALL_ALLOWED_APP");
			if (allowedApplication.isEmpty() == false)
			{
				QVERIFY(network.configureFirewallException(allowedApplication, QStringLiteral("test"), true));
				QVERIFY(network.configureFirewallException(allowedApplication, QStringLiteral("test"), false) == false);
			}
		}
		else if (qEnvironmentVariable("VEYON_TEST_ROOT") == QLatin1String("1"))
		{
			// firewall on, root: VEYON_TEST_FIREWALL_PHASE=add adds an exception for this test binary,
			// "remove" removes it again; each result is compared with the list printed by socketfilterfw
			using State = OsXNetworkFunctions::FirewallApplicationState;
			const auto application = QCoreApplication::applicationFilePath();
			const auto listedState = [&application]() {
				return OsXNetworkFunctions::parseFirewallApplicationState(
					runTool(QStringLiteral("/usr/libexec/ApplicationFirewall/socketfilterfw"), {QStringLiteral("--listapps")}),
					application);
			};
			const auto phase = qEnvironmentVariable("VEYON_TEST_FIREWALL_PHASE");
			if (phase == QLatin1String("add"))
			{
				QCOMPARE(listedState(), State::NotListed);
				QVERIFY(network.configureFirewallException(application, QStringLiteral("test"), true));
				QCOMPARE(listedState(), State::Allowed);
				// adding it twice is fine
				QVERIFY(network.configureFirewallException(application, QStringLiteral("test"), true));
				QCOMPARE(listedState(), State::Allowed);
			}
			else if (phase == QLatin1String("remove"))
			{
				QCOMPARE(listedState(), State::Allowed);
				QVERIFY(network.configureFirewallException(application, QStringLiteral("test"), false));
				QCOMPARE(listedState(), State::NotListed);
				// removing an application which is not listed is fine
				QVERIFY(network.configureFirewallException(application, QStringLiteral("test"), false));
				QCOMPARE(listedState(), State::NotListed);
			}
			else
			{
				QSKIP("set VEYON_TEST_FIREWALL_PHASE to add or remove");
			}
		}
		else
		{
			QSKIP("would modify the system firewall");
		}
	}
};

int main(int argc, char** argv)
{
	QCoreApplication app(argc, argv);

	if (argc == 3 && QByteArray(argv[1]) == "--ping-once")
	{
		// helper mode of pingIgnoresRepliesOfOtherProcesses(): the exit code is the PingResult
		OsXNetworkFunctions network;
		return int(network.ping(QString::fromUtf8(argv[2])));
	}

	VeyonCore core(&app, VeyonCore::Component::CLI, QStringLiteral("OsXNetworkFunctionsTest"));
	OsXNetworkFunctionsTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "OsXNetworkFunctionsTest.moc"
