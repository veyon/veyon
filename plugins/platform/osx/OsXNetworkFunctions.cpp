/*
 * OsXNetworkFunctions.cpp - implementation of OsXNetworkFunctions class
 *
 * This file is part of Veyon - https://veyon.io
 *
 * SPDX-FileCopyrightText: 2026 Veyon Community
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 *
 */

#include <QProcess>
#include <QRegularExpression>
#include <QStringList>

#include "Logger.h"
#include "OsXNetworkFunctions.h"
#include "OsXNetworkNative.h"

#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <future>
#include <ifaddrs.h>
#include <memory>
#include <net/if.h>
#include <net/if_media.h>
#include <net/route.h>
#include <netdb.h>
#include <netinet/icmp6.h>
#include <netinet/in.h>
#include <netinet/ip_icmp.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdlib.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>


namespace {

constexpr auto FirewallTool = "/usr/libexec/ApplicationFirewall/socketfilterfw";
constexpr int FirewallToolTimeout = 5000;

// random bytes of every echo request, used together with the identifier and the source address to
// recognize our own replies (macOS delivers every echo reply to every ICMP datagram socket)
constexpr size_t PingPayloadSize = 16;


class FileDescriptor
{
public:
	explicit FileDescriptor(int fd = -1) :
		m_fd(fd)
	{
	}

	FileDescriptor(const FileDescriptor&) = delete;
	FileDescriptor& operator=(const FileDescriptor&) = delete;

	FileDescriptor(FileDescriptor&& other) noexcept :
		m_fd(other.m_fd)
	{
		other.m_fd = -1;
	}

	FileDescriptor& operator=(FileDescriptor&& other) noexcept
	{
		std::swap(m_fd, other.m_fd);
		return *this;
	}

	~FileDescriptor()
	{
		if (m_fd >= 0)
		{
			::close(m_fd);
		}
	}

	int get() const
	{
		return m_fd;
	}

	bool isValid() const
	{
		return m_fd >= 0;
	}

private:
	int m_fd;
};



uint16_t internetChecksum(const void* data, size_t size)
{
	uint32_t sum = 0;
	const auto bytes = static_cast<const uint8_t*>(data);

	for (size_t i = 0; i + 1 < size; i += 2)
	{
		sum += uint32_t(bytes[i]) << 8 | bytes[i + 1];
	}

	if (size % 2)
	{
		sum += uint32_t(bytes[size - 1]) << 8;
	}

	while (sum >> 16)
	{
		sum = (sum & 0xffff) + (sum >> 16);
	}

	return htons(uint16_t(~sum));
}



struct PingProbe
{
	FileDescriptor socket;
	sockaddr_storage target{};
	bool ipv6 = false;
	uint16_t identifier = 0;
	uint16_t sequence = 1;
	std::array<uint8_t, PingPayloadSize> payload{};
	bool active = false;
};



// result of a (possibly slow) name lookup which is owned by the lookup thread if the caller gives up
struct Resolution
{
	~Resolution()
	{
		if (addresses != nullptr)
		{
			freeaddrinfo(addresses);
		}
	}

	addrinfo* addresses = nullptr;
	int status = EAI_FAIL;
};



// Numeric addresses never touch the resolver. Host names are resolved in a helper thread because
// getaddrinfo() can not be interrupted and may block for much longer than PingProcessTimeout (which is
// the upper bound for a whole ping on Linux); nullptr is returned if the lookup took too long.
std::shared_ptr<Resolution> resolveHost(const QByteArray& host)
{
	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_DGRAM;
	hints.ai_flags = AI_NUMERICHOST;

	auto resolution = std::make_shared<Resolution>();
	resolution->status = getaddrinfo(host.constData(), nullptr, &hints, &resolution->addresses);
	if (resolution->status == 0)
	{
		return resolution;
	}

	resolution = std::make_shared<Resolution>();
	auto done = std::make_shared<std::promise<void>>();
	auto finished = done->get_future();

	std::thread([resolution, done, name = std::string(host.constData())]() {
		addrinfo lookupHints{};
		lookupHints.ai_family = AF_UNSPEC;
		lookupHints.ai_socktype = SOCK_DGRAM;
		resolution->status = getaddrinfo(name.c_str(), nullptr, &lookupHints, &resolution->addresses);
		done->set_value();
	}).detach();

	if (finished.wait_for(std::chrono::milliseconds(PlatformNetworkFunctions::PingProcessTimeout)) != std::future_status::ready)
	{
		return nullptr;
	}

	return resolution;
}



// opens an unprivileged ICMP datagram socket (no root required on macOS) and sends one echo request
bool startPingProbe(PingProbe& probe, const addrinfo* address)
{
	probe.ipv6 = address->ai_family == AF_INET6;
	std::memcpy(&probe.target, address->ai_addr, std::min<size_t>(address->ai_addrlen, sizeof(probe.target)));

	probe.socket = FileDescriptor(::socket(address->ai_family, SOCK_DGRAM, probe.ipv6 ? IPPROTO_ICMPV6 : IPPROTO_ICMP));
	if (probe.socket.isValid() == false)
	{
		vDebug() << "could not create ICMP socket:" << strerror(errno);
		return false;
	}

	::fcntl(probe.socket.get(), F_SETFL, ::fcntl(probe.socket.get(), F_GETFL) | O_NONBLOCK);

	arc4random_buf(&probe.identifier, sizeof(probe.identifier));
	arc4random_buf(probe.payload.data(), probe.payload.size());

	std::array<uint8_t, 8 + PingPayloadSize> packet{};
	packet[0] = probe.ipv6 ? ICMP6_ECHO_REQUEST : ICMP_ECHO;
	packet[4] = uint8_t(probe.identifier >> 8);
	packet[5] = uint8_t(probe.identifier & 0xff);
	packet[6] = uint8_t(probe.sequence >> 8);
	packet[7] = uint8_t(probe.sequence & 0xff);
	std::memcpy(packet.data() + 8, probe.payload.data(), probe.payload.size());

	if (probe.ipv6 == false)
	{
		const auto checksum = internetChecksum(packet.data(), packet.size());
		std::memcpy(packet.data() + 2, &checksum, sizeof(checksum));
	}
	// ICMPv6 checksum (incl. pseudo header) is filled in by the kernel

	probe.active = ::sendto(probe.socket.get(), packet.data(), packet.size(), 0,
							reinterpret_cast<const sockaddr*>(&probe.target), probe.target.ss_len) == ssize_t(packet.size());
	if (probe.active == false)
	{
		// e.g. EHOSTUNREACH / ENETUNREACH (also for a link-local IPv6 address without scope id):
		// there is no way to reach the host, so it can not answer
		vDebug() << "could not send echo request:" << strerror(errno);
	}

	return true;
}



bool isSameAddress(const sockaddr_storage& a, const sockaddr_storage& b)
{
	if (a.ss_family != b.ss_family)
	{
		return false;
	}

	if (a.ss_family == AF_INET)
	{
		return reinterpret_cast<const sockaddr_in&>(a).sin_addr.s_addr == reinterpret_cast<const sockaddr_in&>(b).sin_addr.s_addr;
	}

	if (a.ss_family == AF_INET6)
	{
		const auto& a6 = reinterpret_cast<const sockaddr_in6&>(a);
		const auto& b6 = reinterpret_cast<const sockaddr_in6&>(b);
		// scope ids are only compared if both sides carry one
		return std::memcmp(&a6.sin6_addr, &b6.sin6_addr, sizeof(in6_addr)) == 0 &&
			(a6.sin6_scope_id == 0 || b6.sin6_scope_id == 0 || a6.sin6_scope_id == b6.sin6_scope_id);
	}

	return false;
}



// reads one datagram and checks whether it is the reply to our request: source address, type,
// identifier, sequence and the random payload have to match
bool receiveEchoReply(PingProbe& probe)
{
	std::array<uint8_t, 512> buffer{};
	sockaddr_storage source{};
	socklen_t sourceSize = sizeof(source);

	const auto size = ::recvfrom(probe.socket.get(), buffer.data(), buffer.size(), 0,
								 reinterpret_cast<sockaddr*>(&source), &sourceSize);
	if (size < 0)
	{
		if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
		{
			// e.g. asynchronous ECONNREFUSED/EHOSTUNREACH: this probe can not succeed any more
			vDebug() << "receiving the echo reply failed:" << strerror(errno);
			probe.active = false;
		}
		return false;
	}

	if (isSameAddress(source, probe.target) == false)
	{
		return false;
	}

	size_t offset = 0;
	// IPv4 datagram ICMP sockets deliver the IP header as well
	if (probe.ipv6 == false && size > 0 && (buffer[0] >> 4) == 4)
	{
		offset = size_t(buffer[0] & 0x0f) * 4;
	}

	if (size_t(size) < offset + 8 + probe.payload.size())
	{
		return false;
	}

	const auto icmp = buffer.data() + offset;
	const uint16_t identifier = uint16_t(icmp[4] << 8 | icmp[5]);
	const uint16_t sequence = uint16_t(icmp[6] << 8 | icmp[7]);

	return icmp[0] == (probe.ipv6 ? ICMP6_ECHO_REPLY : ICMP_ECHOREPLY) &&
		identifier == probe.identifier &&
		sequence == probe.sequence &&
		std::memcmp(icmp + 8, probe.payload.data(), probe.payload.size()) == 0;
}



struct FirewallToolResult
{
	bool success = false; // started, finished in time and exited with status 0
	QString output;
};



FirewallToolResult runFirewallTool(const QStringList& arguments)
{
	QProcess process;
	process.start(QString::fromLatin1(FirewallTool), arguments);
	if (process.waitForFinished(FirewallToolTimeout) == false ||
		process.exitStatus() != QProcess::NormalExit)
	{
		process.kill();
		process.waitForFinished(1000);
		return {};
	}

	return {process.exitCode() == 0, QString::fromUtf8(process.readAllStandardOutput())};
}



// index of the interface which is used for the default route of the given address family (0 if none)
unsigned int defaultRouteInterfaceIndex(int addressFamily)
{
	const FileDescriptor routeSocket(::socket(PF_ROUTE, SOCK_RAW, 0));
	if (routeSocket.isValid() == false)
	{
		return 0;
	}

	struct RouteRequest
	{
		rt_msghdr header;
		std::array<char, 2 * sizeof(sockaddr_in6)> addresses;
	} request{};

	// destination and netmask are both all-zero, i.e. 0.0.0.0/0 or ::/0
	const auto addressSize = addressFamily == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
	for (size_t i = 0; i < 2; ++i)
	{
		auto address = reinterpret_cast<sockaddr*>(request.addresses.data() + i * addressSize);
		address->sa_len = uint8_t(addressSize);
		address->sa_family = uint8_t(addressFamily);
	}

	static std::atomic<int> sequenceCounter{1};
	const auto sequence = sequenceCounter++;

	request.header.rtm_msglen = uint16_t(sizeof(rt_msghdr) + 2 * addressSize);
	request.header.rtm_version = RTM_VERSION;
	request.header.rtm_type = RTM_GET;
	request.header.rtm_flags = RTF_UP | RTF_GATEWAY;
	request.header.rtm_addrs = RTA_DST | RTA_NETMASK;
	request.header.rtm_pid = getpid();
	request.header.rtm_seq = sequence;

	if (::write(routeSocket.get(), &request, request.header.rtm_msglen) != request.header.rtm_msglen)
	{
		return 0;
	}

	alignas(rt_msghdr) std::array<char, 2048> reply{};
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);

	while (true)
	{
		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
		if (remaining <= 0)
		{
			return 0;
		}

		pollfd pollDescriptor{routeSocket.get(), POLLIN, 0};
		const auto ready = ::poll(&pollDescriptor, 1, int(remaining));
		if (ready < 0 && errno == EINTR)
		{
			continue;
		}
		if (ready <= 0)
		{
			return 0;
		}

		const auto size = ::read(routeSocket.get(), reply.data(), reply.size());
		if (size < ssize_t(sizeof(rt_msghdr)))
		{
			return 0;
		}

		const auto header = reinterpret_cast<const rt_msghdr*>(reply.data());
		if (header->rtm_pid == getpid() && header->rtm_seq == sequence && header->rtm_type == RTM_GET)
		{
			return header->rtm_errno == 0 ? header->rtm_index : 0;
		}
	}
}



// full 64 bit line speed of an interface in bit/s (ifi_baudrate of struct if_data is only 32 bits wide)
uint64_t interfaceBaudrate(unsigned int interfaceIndex)
{
	int mib[] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, 0};
	size_t size = 0;
	if (sysctl(mib, 6, nullptr, &size, nullptr, 0) != 0 || size == 0)
	{
		return 0;
	}

	std::vector<char> buffer(size);
	if (sysctl(mib, 6, buffer.data(), &size, nullptr, 0) != 0)
	{
		return 0;
	}

	for (size_t offset = 0; offset + sizeof(if_msghdr) <= size;)
	{
		const auto header = reinterpret_cast<const if_msghdr*>(buffer.data() + offset);
		if (header->ifm_msglen == 0)
		{
			break;
		}

		if (header->ifm_type == RTM_IFINFO2 && offset + sizeof(if_msghdr2) <= size)
		{
			const auto header2 = reinterpret_cast<const if_msghdr2*>(header);
			if (header2->ifm_index == interfaceIndex)
			{
				return header2->ifm_data.ifi_baudrate;
			}
		}

		offset += header->ifm_msglen;
	}

	return 0;
}

}



OsXNetworkFunctions::PingResult OsXNetworkFunctions::ping(const QString& hostAddress)
{
	const auto host = hostAddress.toUtf8();
	if (host.isEmpty())
	{
		return PingResult::NameResolutionFailed;
	}

	const auto resolution = resolveHost(host);
	if (resolution == nullptr)
	{
		vWarning() << "resolving" << hostAddress << "took longer than" << PingProcessTimeout << "ms";
		return PingResult::Unknown;
	}

	if (resolution->status != 0 || resolution->addresses == nullptr)
	{
		return PingResult::NameResolutionFailed;
	}

	// ping the first IPv4 and the first IPv6 address in parallel and take the first reply
	const addrinfo* ipv4Address = nullptr;
	const addrinfo* ipv6Address = nullptr;
	for (auto address = resolution->addresses; address != nullptr; address = address->ai_next)
	{
		if (address->ai_family == AF_INET && ipv4Address == nullptr)
		{
			ipv4Address = address;
		}
		else if (address->ai_family == AF_INET6 && ipv6Address == nullptr)
		{
			ipv6Address = address;
		}
	}

	std::vector<PingProbe> probes;
	probes.reserve(2);

	for (const auto address : {ipv4Address, ipv6Address})
	{
		if (address != nullptr)
		{
			PingProbe probe;
			if (startPingProbe(probe, address))
			{
				probes.push_back(std::move(probe));
			}
		}
	}

	if (probes.empty())
	{
		return PingResult::Unknown;
	}

	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(PingTimeout);

	while (true)
	{
		std::vector<pollfd> pollDescriptors;
		std::vector<PingProbe*> pollProbes;
		for (auto& probe : probes)
		{
			if (probe.active)
			{
				pollDescriptors.push_back({probe.socket.get(), POLLIN, 0});
				pollProbes.push_back(&probe);
			}
		}

		// nothing left to wait for (e.g. host unreachable): it can not have answered
		if (pollDescriptors.empty())
		{
			return PingResult::TimedOut;
		}

		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
		if (remaining <= 0)
		{
			return PingResult::TimedOut;
		}

		const auto ready = ::poll(pollDescriptors.data(), nfds_t(pollDescriptors.size()), int(remaining));
		if (ready < 0)
		{
			if (errno == EINTR)
			{
				continue;
			}
			return PingResult::Unknown;
		}

		if (ready == 0)
		{
			return PingResult::TimedOut;
		}

		for (size_t i = 0; i < pollDescriptors.size(); ++i)
		{
			if (pollDescriptors[i].revents & POLLIN)
			{
				// datagrams of other hosts/processes are ignored and we keep waiting until the deadline
				if (receiveEchoReply(*pollProbes[i]))
				{
					return PingResult::ReplyReceived;
				}
			}
			else if (pollDescriptors[i].revents & (POLLERR | POLLHUP | POLLNVAL))
			{
				pollProbes[i]->active = false;
			}
		}
	}
}



int OsXNetworkFunctions::parseFirewallGlobalState(const QString& output)
{
	static const QRegularExpression stateExpression(QStringLiteral("\\(State = (\\d+)\\)"));
	const auto match = stateExpression.match(output);
	return match.hasMatch() ? match.captured(1).toInt() : -1;
}



OsXNetworkFunctions::FirewallApplicationState OsXNetworkFunctions::parseFirewallApplicationState(const QString& output, const QString& applicationPath)
{
	// --listapps prints for every application a line "<n> : <path> " followed by a line
	// "(Allow incoming connections)" (the only wording relied upon, anything else is "not allowed")
	static const QRegularExpression entryExpression(QStringLiteral("^\\d+ : (.+?)\\s*$"));

	const auto lines = output.split(QLatin1Char('\n'));
	for (int i = 0; i < lines.size(); ++i)
	{
		const auto match = entryExpression.match(lines[i]);
		if (match.hasMatch() && match.captured(1) == applicationPath)
		{
			const auto state = lines.value(i + 1).trimmed();
			return state == QLatin1String("(Allow incoming connections)") ?
				FirewallApplicationState::Allowed :
				FirewallApplicationState::NotAllowed;
		}
	}

	return FirewallApplicationState::NotListed;
}



bool OsXNetworkFunctions::configureFirewallException(const QString& applicationPath, const QString& description, bool enabled)
{
	Q_UNUSED(description)

	// The application firewall only knows per-application rules for *incoming* connections and is
	// controlled via socketfilterfw. Changing the rules requires root; an unprivileged --add/--remove
	// exits with status 0 without doing anything, so exit codes can only be trusted for root.

	const auto globalState = runFirewallTool({QStringLiteral("--getglobalstate")});
	const auto globalStateValue = globalState.success ? parseFirewallGlobalState(globalState.output) : -1;
	if (globalStateValue < 0)
	{
		vWarning() << "could not determine the state of the application firewall";
		return false;
	}

	if (globalStateValue == 0)
	{
		// firewall is off, there is nothing to configure
		return true;
	}

	if (geteuid() == 0)
	{
		if (enabled)
		{
			// --add adds the application to the list, --unblockapp sets "allow incoming connections"
			for (const auto& command : {QStringList{QStringLiteral("--add"), applicationPath},
										QStringList{QStringLiteral("--unblockapp"), applicationPath}})
			{
				if (runFirewallTool(command).success == false)
				{
					vCritical() << "socketfilterfw" << command << "failed";
					return false;
				}
			}

			return true;
		}

		if (runFirewallTool({QStringLiteral("--remove"), applicationPath}).success)
		{
			return true;
		}

		// removing an application which is not in the list is fine
		const auto listedApplications = runFirewallTool({QStringLiteral("--listapps")});
		if (listedApplications.success &&
			parseFirewallApplicationState(listedApplications.output, applicationPath) == FirewallApplicationState::NotListed)
		{
			return true;
		}

		vCritical() << "socketfilterfw --remove" << applicationPath << "failed";
		return false;
	}

	// not root: report success only if the wanted state is already in place
	const auto listedApplications = runFirewallTool({QStringLiteral("--listapps")});
	if (listedApplications.success)
	{
		const auto state = parseFirewallApplicationState(listedApplications.output, applicationPath);
		if (enabled ? state == FirewallApplicationState::Allowed : state == FirewallApplicationState::NotListed)
		{
			return true;
		}
	}

	vWarning() << "changing the firewall exception for" << applicationPath << "requires root";

	return false;
}



bool OsXNetworkFunctions::configureSocketKeepalive(Socket socket, bool enabled, int idleTime, int interval, int probes)
{
	const auto fd = static_cast<int>(socket);
	int optval = enabled ? 1 : 0;

	if (setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &optval, sizeof(optval)) < 0)
	{
		vWarning() << "failed to set SO_KEEPALIVE";
		return false;
	}

	if (enabled == false)
	{
		return true;
	}

	// all times are passed in milliseconds but macOS expects seconds for these options
	// (TCP_KEEPALIVE is the idle time, the equivalent of TCP_KEEPIDLE on Linux)
	optval = std::max(1, idleTime / 1000);
	if (setsockopt(fd, IPPROTO_TCP, TCP_KEEPALIVE, &optval, sizeof(optval)) < 0)
	{
		vWarning() << "failed to set TCP_KEEPALIVE";
		return false;
	}

	optval = std::max(1, interval / 1000);
	if (setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &optval, sizeof(optval)) < 0)
	{
		vWarning() << "failed to set TCP_KEEPINTVL";
		return false;
	}

	optval = probes;
	if (setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &optval, sizeof(optval)) < 0)
	{
		vWarning() << "failed to set TCP_KEEPCNT";
		return false;
	}

	return true;
}



QNetworkInterface OsXNetworkFunctions::defaultRouteNetworkInterface()
{
	// 1. the kernel's default route, 2. the primary interface known to SystemConfiguration. The latter
	// covers setups where RTM_GET finds no unscoped default route (e.g. an interface-scoped IPv6 default
	// route, which is the only one on some machines).
	for (const auto addressFamily : {AF_INET, AF_INET6})
	{
		const auto index = defaultRouteInterfaceIndex(addressFamily);
		if (index > 0)
		{
			const auto networkInterface = QNetworkInterface::interfaceFromIndex(int(index));
			if (networkInterface.isValid())
			{
				return networkInterface;
			}
		}
	}

	for (const auto addressFamily : {AF_INET, AF_INET6})
	{
		const auto name = OsXNetworkNative::primaryInterfaceName(addressFamily);
		if (name.isEmpty() == false)
		{
			const auto networkInterface = QNetworkInterface::interfaceFromName(name);
			if (networkInterface.isValid())
			{
				return networkInterface;
			}
		}
	}

	return {};
}



int OsXNetworkFunctions::speedFromEthernetMedia(int mediaActive)
{
	if ((mediaActive & IFM_NMASK) != IFM_ETHER)
	{
		return 0;
	}

	switch (IFM_SUBTYPE(mediaActive))
	{
	case IFM_HPNA_1: return 1;
	case IFM_10_T:
	case IFM_10_2:
	case IFM_10_5:
	case IFM_10_STP:
	case IFM_10_FL: return 10;
	case IFM_100_TX:
	case IFM_100_FX:
	case IFM_100_T4:
	case IFM_100_VG:
	case IFM_100_T2: return 100;
	case IFM_1000_SX:
	case IFM_1000_LX:
	case IFM_1000_CX:
	case IFM_1000_T:
	case IFM_1000_CX_SGMII:
	case IFM_1000_KX: return 1000;
	case IFM_2500_T: return 2500;
	case IFM_5000_T: return 5000;
	case IFM_10G_SR:
	case IFM_10G_LR:
	case IFM_10G_CX4:
	case IFM_10G_T:
	case IFM_10G_KX4:
	case IFM_10G_KR:
	case IFM_10G_CR1:
	case IFM_10G_ER: return 10000;
	case IFM_20G_KR2: return 20000;
	default: break;
	}

	return 0;
}



int OsXNetworkFunctions::networkInterfaceSpeedInMBitPerSecond(const QNetworkInterface& networkInterface)
{
	if (networkInterface.isValid() == false)
	{
		return 0;
	}

	const auto name = networkInterface.name().toUtf8();

	ifmediareq mediaRequest{};
	std::strncpy(mediaRequest.ifm_name, name.constData(), sizeof(mediaRequest.ifm_name) - 1);

	const FileDescriptor mediaSocket(::socket(AF_INET, SOCK_DGRAM, 0));
	const auto hasMedia = mediaSocket.isValid() && ioctl(mediaSocket.get(), SIOCGIFMEDIA, &mediaRequest) == 0;

	if (hasMedia && (mediaRequest.ifm_active & IFM_NMASK) == IFM_IEEE80211)
	{
		// the baudrate of a Wi-Fi interface is the maximum PHY rate, CoreWLAN knows the current one
		// (0 if not associated, like Linux reports no speed for an interface without link)
		return OsXNetworkNative::wifiTransmitRateInMBitPerSecond(networkInterface.name());
	}

	if (hasMedia && (mediaRequest.ifm_active & IFM_NMASK) == IFM_ETHER)
	{
		if ((mediaRequest.ifm_status & IFM_AVALID) && (mediaRequest.ifm_status & IFM_ACTIVE) == 0)
		{
			// no link
			return 0;
		}

		if (const auto speed = speedFromEthernetMedia(mediaRequest.ifm_active); speed > 0)
		{
			return speed;
		}
	}

	return int(std::min<uint64_t>(interfaceBaudrate(networkInterface.index()) / (1000 * 1000), INT_MAX));
}
