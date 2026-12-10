// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QMessageBox>
#include <QScreen>
#include <QTcpSocket>

#include "AuthenticationCredentials.h"
#include "Computer.h"
#include "ComputerController.h"
#include "CryptoCore.h"
#include "DemoClient.h"
#include "DemoConfigurationPage.h"
#include "DemoFeaturePlugin.h"
#include "DemoServer.h"
#include "DemoServerPinRequest.h"
#include "DemoTls.h"
#include "FeatureManager.h"
#include "FeatureWorkerManager.h"
#include "HostAddress.h"
#include "Logger.h"
#include "VeyonConfiguration.h"
#include "VeyonMasterInterface.h"
#include "VeyonServerInterface.h"
#include "VeyonWorkerInterface.h"
#include "pki/TlsConfiguration.h"
#include "platform/CoreFunctions.h"
#include "platform/Platform.h"
#include "platform/SessionFunctions.h"

#include <algorithm>


DemoFeaturePlugin::DemoFeaturePlugin(QObject* parent) :
	QObject(parent),
	m_demoFeature(QStringLiteral("Demo"),
				  Feature::Flag::Mode | Feature::Flag::AllComponents,
				  Feature::Uid("6f4cd922-b63e-40bf-9451-536065c7cdf9"),
				  Feature::Uid(),
				  tr("Demo"), tr("Stop demo"),
				  tr("Share your screen or allow a user to share his screen with other users."),
				  QStringLiteral(":/demo/demo.png")),
	m_demoClientFullScreenFeature(QStringLiteral("FullScreenDemo"),
								  Feature::Flag::Meta | Feature::Flag::AllComponents,
								  Feature::Uid("7b6231bd-eb89-45d3-af32-f70663b2f878"),
								  {}, tr("Full screen demo"), {}, {}),
	m_demoClientWindowFeature(QStringLiteral("WindowDemo"),
							  Feature::Flag::Meta | Feature::Flag::AllComponents,
							  Feature::Uid("ae45c3db-dc2e-4204-ae8b-374cdab8c62c"),
							  {}, tr("Window demo"), {}, {}),
	m_shareOwnScreenFullScreenFeature(QStringLiteral("ShareOwnScreenFullScreen"),
									  Feature::Flag::Mode | Feature::Flag::AllComponents,
									  Feature::Uid("07b375e1-8ab6-4b48-bcb7-75fb3d56035b"),
									  m_demoFeature.uid(),
									  tr("Share your own screen in fullscreen mode"), {},
									  tr("In this mode your screen is being displayed in "
										 "full screen mode on all computers while the input "
										 "devices of the users are locked."),
									  QStringLiteral(":/demo/presentation-fullscreen.png")),
	m_shareOwnScreenWindowFeature(QStringLiteral("ShareOwnScreenWindow"),
								  Feature::Flag::Mode | Feature::Flag::AllComponents,
								  Feature::Uid("68c55fb9-127e-4c9f-9c90-28b998bf1a47"),
								  m_demoFeature.uid(),
								  tr("Share your own screen in a window"), {},
								  tr("In this mode your screen being displayed in a "
									 "window on all computers. The users are "
									 "able to switch to other windows as needed."),
								  QStringLiteral(":/demo/presentation-window.png")),
	m_shareUserScreenFullScreenFeature(QStringLiteral("ShareUserScreenFullScreen"),
									   Feature::Flag::Mode | Feature::Flag::AllComponents,
									   Feature::Uid("b4e542e2-1deb-48ac-910a-bbf8ac9a0bde"),
									   m_demoFeature.uid(),
									   tr("Share selected user's screen in fullscreen mode"), {},
									   tr("In this mode the screen of the selected user is being displayed "
										  "in full screen mode on all computers while the input "
										  "devices of the users are locked."),
									   QStringLiteral(":/demo/presentation-fullscreen.png")),
	m_shareUserScreenWindowFeature(QStringLiteral("ShareUserScreenWindow"),
								   Feature::Flag::Mode | Feature::Flag::AllComponents,
								   Feature::Uid("ebfc5ec4-f725-4bfc-a93a-c6d4864c6806"),
								   m_demoFeature.uid(),
								   tr("Share selected user's screen in a window"), {},
								   tr("In this mode the screen of the selected user being displayed "
									  "in a window on all computers. The users are "
									  "able to switch to other windows as needed."),
								   QStringLiteral(":/demo/presentation-window.png")),
	m_demoServerFeature(QStringLiteral("DemoServer"),
						Feature::Flag::Session | Feature::Flag::Service | Feature::Flag::Worker,
						Feature::Uid("e4b6e743-1f5b-491d-9364-e091086200f4"),
						m_demoFeature.uid(),
						{}, {}, {}),
	m_staticFeatures({m_demoFeature, m_demoServerFeature,
					  m_demoClientFullScreenFeature, m_demoClientWindowFeature,
					  m_shareOwnScreenFullScreenFeature, m_shareOwnScreenWindowFeature,
					  m_shareUserScreenFullScreenFeature, m_shareUserScreenWindowFeature}),
	m_demoAccessToken(Veyon::Crypto::SecureBuffer::fromByteArray(CryptoCore::generateChallenge())),
	m_configuration(&VeyonCore::config()),
	m_demoServer(nullptr),
	m_demoClient(nullptr)
{
	connect(qGuiApp, &QGuiApplication::screenAdded, this, &DemoFeaturePlugin::addScreen);
	connect(qGuiApp, &QGuiApplication::screenRemoved, this, &DemoFeaturePlugin::removeScreen);
	connect(&m_demoServerControlTimer, &QTimer::timeout, this, &DemoFeaturePlugin::controlDemoServer);

	updateFeatures();
}



Feature::Uid DemoFeaturePlugin::metaFeature(Feature::Uid featureUid) const
{
	if (featureUid == m_shareOwnScreenFullScreenFeature.uid() ||
		featureUid == m_shareUserScreenFullScreenFeature.uid())
	{
		return m_demoClientFullScreenFeature.uid();
	}
	else if (featureUid == m_shareOwnScreenWindowFeature.uid() ||
			 featureUid == m_shareUserScreenWindowFeature.uid())
	{
		return m_demoClientWindowFeature.uid();
	}

	return FeatureProviderInterface::metaFeature(featureUid);
}



QStringList DemoFeaturePlugin::sensitiveArguments(Feature::Uid featureUid) const
{
	if (hasFeature(featureUid))
	{
		return sensitiveArgumentKeys({Argument::DemoAccessToken, Argument::VncServerPassword});
	}

	return {};
}



bool DemoFeaturePlugin::controlFeature(Feature::Uid featureUid,
									   Operation operation,
									   const QVariantMap& arguments,
									   const ComputerControllerList& computerControllers)
{
	if (featureUid == m_demoServerFeature.uid())
	{
		return controlDemoServerFeature(operation, arguments, computerControllers, false);
	}

	if (featureUid == m_demoClientFullScreenFeature.uid() || featureUid == m_demoClientWindowFeature.uid())
	{
		return controlDemoClient(featureUid, operation, arguments, computerControllers);
	}

	return false;
}



bool DemoFeaturePlugin::controlDemoServerFeature(Operation operation, const QVariantMap& arguments,
												 const ComputerControllerList& computerControllers, bool startedByMaster)
{
	// may be called from a different thread (e.g. by the WebAPI plugin) than the one the control
	// timer runs in, so the demo server state is protected by a mutex
	if (operation == Operation::Start)
	{
		auto demoServerArguments = arguments;
		if (startedByMaster == false)
		{
			// the status request and the pinned clients are decided here, never by the caller (review P5)
			demoServerArguments.remove(argToString(Argument::DemoServerRequestId));
			demoServerArguments.remove(argToString(Argument::DemoServerPinnedClientsOnly));
			// a demo server started by another caller than the master UI (WebAPI): the pin is asked
			// for here so that its demo clients connect with TLS (05-tls.md §8a.2, D-5)
			if (isExternalCallerWithEventLoop())
			{
				demoServerArguments = startExternalPinRequest(demoServerArguments, computerControllers);
			}
		}
		{
			QMutexLocker locker(&m_demoServerMutex);
			m_demoServerArguments = demoServerArguments;
			m_demoServerControlInterfaces = computerControllers;
		}
		setDemoServerActive(true);
		// send the start command right away since the control timer only repeats it
		controlDemoServer();
	}
	else if (operation == Operation::Stop)
	{
		// only the stop of its own demo server ends the pin request (review P4)
		stopExternalPinRequest(computerControllers);
		setDemoServerActive(false);
		{
			QMutexLocker locker(&m_demoServerMutex);
			m_demoServerControlInterfaces = computerControllers;
		}
		controlDemoServer();
		QMutexLocker locker(&m_demoServerMutex);
		m_demoServerControlInterfaces.clear();
	}
	else
	{
		return false;
	}

	return true;
}



bool DemoFeaturePlugin::startFeature(VeyonMasterInterface& master, const Feature& feature,
									 const ComputerControllerList& computerControllers)
{
	if (feature == m_shareOwnScreenWindowFeature || feature == m_shareOwnScreenFullScreenFeature)
	{
		const auto demoServerController = master.localSessionControlInterface().weakPointer();
		auto request = demoServerPinRequest(master, feature, demoServerController);

		// start demo server
		controlDemoServerFeature(Operation::Start, withStatusRequest({}, request), {demoServerController}, true);

		// start demo clients once the demo server is ready
		request->addDemoClientStarts({{feature == m_shareOwnScreenFullScreenFeature ? m_demoClientFullScreenFeature.uid() :
																					  m_demoClientWindowFeature.uid(),
									   {},
									   computerControllers}});

		return true;
	}

	if (feature == m_shareUserScreenWindowFeature || feature == m_shareUserScreenFullScreenFeature)
	{
		const auto selectedComputerControllers = master.selectedComputerControllers();
		if (selectedComputerControllers.size() < 1)
		{
			QMessageBox::critical(master.mainWindow(), feature.name(),
								  tr("Please select a user screen to share."));
			return true;
		}

		if (selectedComputerControllers.size() > 1)
		{
			QMessageBox::critical(master.mainWindow(), feature.name(),
								  tr("Please select only one user screen to share."));
			return true;
		}

		auto vncServerPortOffset = 0;
		auto demoServerPort = VeyonCore::config().demoServerPort();

		const auto& demoServerInterface = selectedComputerControllers.constFirst();
		const auto demoServerHost = demoServerInterface->computer().hostName();
		const auto primaryServerPort = HostAddress::parsePortNumber(demoServerHost);

		if (primaryServerPort > 0)
		{
			const auto sessionId = primaryServerPort - VeyonCore::config().veyonServerPort();
			vncServerPortOffset = sessionId;
			demoServerPort += sessionId;
		}

		auto userDemoControlInterfaces = computerControllers;
		userDemoControlInterfaces.removeAll(demoServerInterface);

		// never send a (potentially fullscreen) demo client to the master
		// computer itself: it is listed as a regular room computer but has to
		// keep control over the running demonstration - it receives a dedicated
		// window demo below instead
		userDemoControlInterfaces.removeLocalHostInterfaces();

		const QVariantMap demoClientArgs{
			{argToString(Argument::DemoServerHost), HostAddress::parseHost(demoServerHost)},
			{argToString(Argument::DemoServerPort), demoServerPort},
		};

		auto request = demoServerPinRequest(master, feature, demoServerInterface);

		// start demo server
		controlDemoServerFeature(Operation::Start,
								 withStatusRequest({
													   {argToString(Argument::VncServerPortOffset), vncServerPortOffset},
													   {argToString(Argument::DemoServerPort), demoServerPort},
												   },
												   request),
								 selectedComputerControllers, true);

		// start demo clients once the demo server is ready
		request->addDemoClientStarts({{feature == m_shareUserScreenFullScreenFeature ? m_demoClientFullScreenFeature.uid() :
																					   m_demoClientWindowFeature.uid(),
									   demoClientArgs, userDemoControlInterfaces},
									  {m_demoClientWindowFeature.uid(), demoClientArgs, {master.localSessionControlInterface().weakPointer()}}});

		return true;
	}

	const auto screenIndex = m_screenSelectionFeatures.indexOf(feature);
	if (screenIndex >= 0)
	{
		m_screenSelection = screenIndex;

		updateFeatures();
	}

	return false;
}



bool DemoFeaturePlugin::stopFeature(VeyonMasterInterface& master, const Feature& feature,
									const ComputerControllerList& computerControllers)
{
	if (feature == m_demoFeature ||
		feature == m_shareOwnScreenWindowFeature || feature == m_shareOwnScreenFullScreenFeature ||
		feature == m_shareUserScreenWindowFeature || feature == m_shareUserScreenFullScreenFeature)
	{
		const auto localSessionController = master.localSessionControlInterface().weakPointer();

		// demo clients still waiting for the demo server
		if (m_demoServerPinRequest)
		{
			auto stoppedComputerControllers = computerControllers;
			stoppedComputerControllers.append(localSessionController);
			m_demoServerPinRequest->removeComputerControllers(stoppedComputerControllers);
		}

		controlFeature(m_demoClientFullScreenFeature.uid(), Operation::Stop, {}, computerControllers);
		controlFeature(m_demoClientWindowFeature.uid(), Operation::Stop, {}, computerControllers);

		controlFeature(m_demoClientWindowFeature.uid(), Operation::Stop, {}, {localSessionController});

		// no demo clients left (started or waiting)?
		if (m_demoServerClients.isEmpty() &&
			(m_demoServerPinRequest.isNull() || m_demoServerPinRequest->hasPendingDemoClientStarts() == false))
		{
			cancelDemoServerPinRequest();

			// then we can stop the server
			setDemoServerActive(false);

			// reset demo access token
			m_demoAccessToken = Veyon::Crypto::SecureBuffer::fromByteArray(CryptoCore::generateChallenge());
		}

		controlDemoServer();

		return true;
	}

	return false;
}



bool DemoFeaturePlugin::handleFeatureMessage(ComputerController::Pointer computerController, const FeatureMessage& message)
{
	if (message.featureUid() != m_demoServerFeature.uid() ||
		message.command<FeatureCommand>() != FeatureCommand::ReportDemoServerStatus)
	{
		return false;
	}

	// only the demo server of the demo being started is asked for its pin
	if (m_demoServerPinRequest && computerController && computerController.data() == m_demoServerController.data())
	{
		m_demoServerPinRequest->handleServerStatus(message.argument(Argument::DemoServerRequestId).toString(),
												   message.argument(Argument::DemoServerCertificatePin).toString(),
												   static_cast<DemoTls::ServerError>(message.argument(Argument::DemoServerError).toInt()));
	}

	// never call into the request with the mutex locked: a failing request clears it
	QPointer<DemoServerPinRequest> externalPinRequest;
	{
		QMutexLocker locker(&m_externalPinRequestMutex);
		if (computerController && computerController.data() == m_externalDemoServerController.data())
		{
			externalPinRequest = m_externalPinRequest.data();
		}
	}
	if (externalPinRequest)
	{
		const auto requestId = message.argument(Argument::DemoServerRequestId).toString();
		const auto pin = message.argument(Argument::DemoServerCertificatePin).toString();
		const auto error = static_cast<DemoTls::ServerError>(message.argument(Argument::DemoServerError).toInt());
		const auto request = externalPinRequest;
		// in the request's thread (the caller's), queued if the controller lives elsewhere
		QMetaObject::invokeMethod(request, [request, requestId, pin, error]() {
			if (request)
			{
				request->handleServerStatus(requestId, pin, error);
			}
		});
	}

	return true;
}



bool DemoFeaturePlugin::handleFeatureMessage(VeyonServerInterface& server,
											 const MessageContext& messageContext,
											 const FeatureMessage& message)
{
	if (message.featureUid() == m_demoServerFeature.uid())
	{
		if (message.command<FeatureCommand>() == FeatureCommand::StartDemoServer)
		{
			addDemoServerStatusReceiver(messageContext);

			// add VNC server password and endpoint to message - the Unix domain socket of
			// veyon-capture-helper (02-ipc.md §1a.5) belongs to this server's session only; the demo
			// server gets a key whenever the master is connected with TLS (05-tls.md §8a.1), which
			// is decided here and never taken from the message
			FeatureMessage workerMessage{message};
			workerMessage.addArgument(Argument::VncServerPassword, VeyonCore::authenticationCredentials().internalVncServerPassword().toUnprotectedByteArray())
				.addArgument(Argument::VncServerPort, server.vncServerBasePort() + message.argument(Argument::VncServerPortOffset).toInt())
				.addArgument(Argument::VncServerLocalSocketPath, server.vncServerLocalSocketPath())
				.addArgument(Argument::DemoServerCertificateRequested, messageContext.isSecureTransport());

			vDebug() << "demo server key requested:" << workerMessage.argument(Argument::DemoServerCertificateRequested).toBool();

			server.featureWorkerManager().sendMessageToManagedSystemWorker(workerMessage);
		}
		else if (message.command<FeatureCommand>() == FeatureCommand::StopDemoServer)
		{
			m_demoServerStatusReceivers.clear();

			if (server.featureWorkerManager().isWorkerRunning(m_demoServerFeature.uid()))
			{
				server.featureWorkerManager().sendMessageToManagedSystemWorker(message);
			}
		}
		else if (message.command<FeatureCommand>() != FeatureCommand::ReportDemoServerStatus)
		{
			// forward message to worker
			server.featureWorkerManager().sendMessageToManagedSystemWorker(message);
		}

		return true;
	}

	if (message.featureUid() == m_demoClientFullScreenFeature.uid() ||
		message.featureUid() == m_demoClientWindowFeature.uid())
	{
		// if a demo server is started, it's likely that the demo accidentally was
		// started on master computer as well therefore we deny starting a demo on
		// hosts on which a demo server is running - exception: debug mode
		if (message.featureUid() == m_demoClientFullScreenFeature.uid() &&
			server.featureWorkerManager().isWorkerRunning(m_demoServerFeature.uid()) &&
			VeyonCore::config().logLevel() < Logger::LogLevel::Debug)
		{
			return false;
		}

		if (message.command<FeatureCommand>() == FeatureCommand::StopDemoClient &&
			server.featureWorkerManager().isWorkerRunning(message.featureUid()) == false)
		{
			return true;
		}

		if (VeyonCore::platform().sessionFunctions().currentSessionHasUser() == false)
		{
			vDebug() << "not starting demo client since not running in a user session";
			return true;
		}

		auto socket = qobject_cast<QTcpSocket*>(messageContext.ioDevice());
		if (socket == nullptr)
		{
			vCritical() << "invalid socket";
			return false;
		}

		if (message.command<FeatureCommand>() == FeatureCommand::StartDemoClient &&
			message.argument(Argument::DemoServerHost).toString().isEmpty())
		{
			// set the peer address as demo server host
			server.featureWorkerManager().sendMessageToManagedSystemWorker(
				FeatureMessage{message}
					.addArgument(Argument::DemoServerHost, socket->peerAddress().toString()));
		}
		else
		{
			// forward message to worker
			server.featureWorkerManager().sendMessageToManagedSystemWorker(message);
		}

		return true;
	}

	return false;
}



bool DemoFeaturePlugin::handleFeatureMessageFromWorker(VeyonServerInterface& server, const FeatureMessage& message)
{
	if (message.featureUid() != m_demoServerFeature.uid() ||
		message.command<FeatureCommand>() != FeatureCommand::ReportDemoServerStatus)
	{
		return false;
	}

	// pass on the pin or the error only
	FeatureMessage status{m_demoServerFeature.uid(), FeatureCommand::ReportDemoServerStatus};
	if (message.hasArgument(Argument::DemoServerCertificatePin))
	{
		status.addArgument(Argument::DemoServerCertificatePin, message.argument(Argument::DemoServerCertificatePin).toString());
	}
	if (message.hasArgument(Argument::DemoServerError))
	{
		status.addArgument(Argument::DemoServerError, message.argument(Argument::DemoServerError).toInt());
	}
	if (message.hasArgument(Argument::DemoServerRequestId))
	{
		status.addArgument(Argument::DemoServerRequestId,
						   message.argument(Argument::DemoServerRequestId).toString().left(MaximumRequestIdLength));
	}

	const auto receivers = std::exchange(m_demoServerStatusReceivers, {});
	for (const auto& receiver : receivers)
	{
		// closed connections have ioDevice=nullptr
		if (receiver.ioDevice())
		{
			server.sendFeatureMessageReply(receiver, status);
		}
	}

	return true;
}



bool DemoFeaturePlugin::handleFeatureMessage(VeyonWorkerInterface& worker, const FeatureMessage& message)
{
	if (message.featureUid() == m_demoServerFeature.uid())
	{
		switch (message.command<FeatureCommand>())
		{
		case FeatureCommand::StartDemoServer:
			return startDemoServer(worker, message);

		case FeatureCommand::StopDemoServer:
			if (m_demoServer)
			{
				m_demoServer->terminate();
			}
			m_demoServer = nullptr;
			m_demoServerCertificatePin.clear();
			m_demoServerStopped = true;

			QCoreApplication::quit();

			return true;

		default:
			break;
		}
	}
	else if (message.featureUid() == m_demoClientFullScreenFeature.uid() ||
			 message.featureUid() == m_demoClientWindowFeature.uid())
	{
		switch (message.command<FeatureCommand>())
		{
		case FeatureCommand::StartDemoClient:
			startDemoClient(message);
			return true;

		case FeatureCommand::StopDemoClient:
			delete m_demoClient;
			m_demoClient = nullptr;

			QCoreApplication::quit();

			return true;

		default:
			break;
		}
	}

	return false;
}



bool DemoFeaturePlugin::isFeatureActive(VeyonServerInterface& server, Feature::Uid featureUid) const
{
	return featureUid == m_demoFeature.uid() &&
		(server.featureWorkerManager().isWorkerRunning(m_demoClientFullScreenFeature.uid()) ||
		 server.featureWorkerManager().isWorkerRunning(m_demoClientWindowFeature.uid()));
}



ConfigurationPage* DemoFeaturePlugin::createConfigurationPage()
{
	return new DemoConfigurationPage(m_configuration);
}



void DemoFeaturePlugin::addScreen(QScreen* screen)
{
	m_screens = QGuiApplication::screens();

	const auto screenIndex = m_screens.indexOf(screen) + 1;
	if (m_screenSelection > ScreenSelectionNone &&
		screenIndex <= m_screenSelection)
	{
		m_screenSelection++;
	}

	updateFeatures();
}



void DemoFeaturePlugin::removeScreen(QScreen* screen)
{
	const auto screenIndex = m_screens.indexOf(screen) + 1;
	if (screenIndex == m_screenSelection)
	{
		m_screenSelection = ScreenSelectionNone;
	}

	m_screens = QGuiApplication::screens();

	m_screenSelection = qMin(m_screenSelection, m_screens.size());

	updateFeatures();
}



void DemoFeaturePlugin::updateFeatures()
{
	m_screenSelectionFeatures.clear();

	if (m_screens.size() > 1)
	{
		m_screenSelectionFeatures.reserve(m_screens.size() + 1);

		auto allScreensFlags = Feature::Flag::Option | Feature::Flag::Master;
		if (m_screenSelection <= ScreenSelectionNone)
		{
			allScreensFlags |= Feature::Flag::Checked;
		}

		m_screenSelectionFeatures.append(Feature{QStringLiteral("DemoAllScreens"),
												 allScreensFlags,
												 Feature::Uid("2aca1e9f-25f9-4d0f-9729-01b03c80ab28"),
												 m_demoFeature.uid(),
												 tr("All screens"),
												 {},
												 {},
												 {}});

		int index = 1;
		for (auto screen : std::as_const(m_screens))
		{
			const auto name = QStringLiteral("DemoScreen%1").arg(index);
			const auto screenName = VeyonCore::screenName(*screen, index);

			auto flags = Feature::Flag::Option | Feature::Flag::Master;
			if (index == m_screenSelection)
			{
				flags |= Feature::Flag::Checked;
			}

			m_screenSelectionFeatures.append(Feature{name, flags, Feature::Uid::createUuidV5(m_demoFeature.uid(), name), m_demoFeature.uid(), screenName, {}, {}, {}});
			++index;
		}
	}

	m_features = m_staticFeatures + m_screenSelectionFeatures;

	const auto master = VeyonCore::instance()->findChild<VeyonMasterInterface*>();
	if (master)
	{
		master->reloadSubFeatures();
	}
}



QRect DemoFeaturePlugin::viewportFromScreenSelection() const
{
	if (m_screenSelection <= ScreenSelectionNone)
	{
		return {};
	}

	QPoint minimumScreenPosition{};
	for (const auto* screen : m_screens)
	{
		minimumScreenPosition.setX(qMin(minimumScreenPosition.x(), screen->geometry().x()));
		minimumScreenPosition.setY(qMin(minimumScreenPosition.y(), screen->geometry().y()));
	}

	const auto screen = m_screens.value(m_screenSelection - 1);
	if (screen)
	{
		// QScreen::geometry() keeps the native position of the screen but scales its size by the
		// screen's scale factor, while the demo framebuffer always has native pixels
		const auto geometry = screen->geometry();
		return QRect{geometry.topLeft(), geometry.size() * screen->devicePixelRatio()}.translated(-minimumScreenPosition);
	}

	return {};
}



void DemoFeaturePlugin::setDemoServerActive(bool active)
{
	{
		QMutexLocker locker(&m_demoServerMutex);
		m_demoServerActive = active;
	}

	// controlFeature() may be called from a different thread (e.g. by the WebAPI plugin)
	// while timers can only be started and stopped from the thread they belong to - don't block
	// since that thread may not run an event loop (e.g. in the Windows service), in which case
	// the timer never fires and StartDemoServer is only sent once by controlFeature()
	QMetaObject::invokeMethod(&m_demoServerControlTimer, [this, active]() {
		if (active)
		{
			m_demoServerControlTimer.start(DemoServerControlInterval);
		}
		else
		{
			m_demoServerControlTimer.stop();
		}
	});
}



void DemoFeaturePlugin::controlDemoServer()
{
	bool demoServerActive = false;
	QVariantMap demoServerArguments;
	ComputerControllerList demoServerControlInterfaces;
	{
		QMutexLocker locker(&m_demoServerMutex);
		demoServerActive = m_demoServerActive;
		demoServerArguments = m_demoServerArguments;
		demoServerControlInterfaces = m_demoServerControlInterfaces;
	}

	if (demoServerActive)
	{
		const auto demoServerPort = demoServerArguments.value(argToString(Argument::DemoServerPort),
															  VeyonCore::config().demoServerPort() + VeyonCore::sessionId())
										.toInt();
		const auto vncServerPortOffset = demoServerArguments.value(argToString(Argument::VncServerPortOffset),
																   VeyonCore::sessionId())
											 .toInt();
		const auto demoAccessToken = demoServerArguments.value(argToString(Argument::DemoAccessToken),
															   m_demoAccessToken.toUnprotectedByteArray())
										 .toByteArray();

		FeatureMessage startDemoServerMessage{m_demoServerFeature.uid(), FeatureCommand::StartDemoServer};
		startDemoServerMessage.addArgument(Argument::DemoAccessToken, demoAccessToken)
			.addArgument(Argument::VncServerPortOffset, vncServerPortOffset)
			.addArgument(Argument::DemoServerPort, demoServerPort);

		const auto requestId = demoServerArguments.value(argToString(Argument::DemoServerRequestId)).toString();
		if (requestId.isEmpty() == false)
		{
			startDemoServerMessage.addArgument(Argument::DemoServerRequestId, requestId);
		}
		if (demoServerArguments.value(argToString(Argument::DemoServerPinnedClientsOnly)).toBool())
		{
			startDemoServerMessage.addArgument(Argument::DemoServerPinnedClientsOnly, true);
		}

		sendFeatureMessage(startDemoServerMessage, demoServerControlInterfaces);
	}
	else
	{
		sendFeatureMessage(FeatureMessage{m_demoServerFeature.uid(), FeatureCommand::StopDemoServer},
						   demoServerControlInterfaces);
	}
}



bool DemoFeaturePlugin::controlDemoClient(Feature::Uid featureUid, Operation operation, const QVariantMap& arguments,
										  const ComputerControllerList& computerControllers, bool pinRequested)
{
	if (operation == Operation::Start && pinRequested == false &&
		arguments.value(argToString(Argument::DemoServerCertificatePin)).toString().isEmpty() &&
		addExternalDemoClientStart(featureUid, arguments, computerControllers))
	{
		// started once the pin of the demo server is known
		return true;
	}

	if (operation == Operation::Stop)
	{
		QPointer<DemoServerPinRequest> request;
		{
			QMutexLocker locker(&m_externalPinRequestMutex);
			request = m_externalPinRequest.data();
		}
		if (request)
		{
			QMetaObject::invokeMethod(request, [request, computerControllers]() {
				if (request)
				{
					request->removeComputerControllers(computerControllers);
				}
			});
		}
	}

	if (operation == Operation::Start)
	{
		const auto demoAccessToken = arguments.value(argToString(Argument::DemoAccessToken),
													 m_demoAccessToken.toUnprotectedByteArray())
										 .toByteArray();
		const auto demoServerHost = arguments.value(argToString(Argument::DemoServerHost)).toString();
		const auto demoServerPort = arguments.value(argToString(Argument::DemoServerPort),
													VeyonCore::config().demoServerPort() + VeyonCore::sessionId())
										.toInt();

		QRect viewport{
			arguments.value(argToString(Argument::ViewportX)).toInt(),
			arguments.value(argToString(Argument::ViewportY)).toInt(),
			arguments.value(argToString(Argument::ViewportWidth)).toInt(),
			arguments.value(argToString(Argument::ViewportHeight)).toInt()};

		if (viewport.isNull() || viewport.isEmpty())
		{
			viewport = viewportFromScreenSelection();
		}

		const auto disableUpdates = m_configuration.slowDownThumbnailUpdates();

		for (const auto& computerController : computerControllers)
		{
			m_demoServerClients += computerController;

			if (disableUpdates)
			{
				computerController->setUpdateMode(ComputerController::UpdateMode::Disabled);
			}
		}

		FeatureMessage startDemoClientMessage{featureUid, FeatureCommand::StartDemoClient};
		startDemoClientMessage.addArgument(Argument::DemoAccessToken, demoAccessToken)
			.addArgument(Argument::DemoServerHost, demoServerHost)
			.addArgument(Argument::DemoServerPort, demoServerPort)
			.addArgument(Argument::Viewport, viewport);

		// without a pin the demo client connects plain (demo server of a 4.11 master, or TLS disabled,
		// 05-tls.md §8a.2)
		const auto demoServerCertificatePin = arguments.value(argToString(Argument::DemoServerCertificatePin)).toString();
		if (demoServerCertificatePin.isEmpty() == false)
		{
			startDemoClientMessage.addArgument(Argument::DemoServerCertificatePin, demoServerCertificatePin);
		}

		sendFeatureMessage(startDemoClientMessage, computerControllers);

		return true;
	}

	if (operation == Operation::Stop)
	{
		const auto enableUpdates = m_configuration.slowDownThumbnailUpdates();

		for (const auto& computerController : computerControllers)
		{
			m_demoServerClients.removeAll(computerController);

			if (enableUpdates &&
				computerController->updateMode() == ComputerController::UpdateMode::Disabled)
			{
				computerController->setUpdateMode(ComputerController::UpdateMode::Monitoring);
			}
		}

		sendFeatureMessage(FeatureMessage{featureUid, FeatureCommand::StopDemoClient}, computerControllers);

		return true;
	}

	return false;
}



DemoServerPinRequest* DemoFeaturePlugin::demoServerPinRequest(VeyonMasterInterface& master, const Feature& feature,
															  const ComputerController::Pointer& demoServerController)
{
	// further demo clients for the same demo server (e.g. mode enforcement, review F2) share its request
	if (m_demoServerPinRequest && m_demoServerPinRequest->isFailed() == false &&
		m_demoServerController == demoServerController.data())
	{
		return m_demoServerPinRequest;
	}

	cancelDemoServerPinRequest();

	auto request = new DemoServerPinRequest(TlsConfiguration::clientMode(VeyonCore::config()), DemoServerPinRequest::DefaultTimeout, this);
	m_demoServerPinRequest = request;
	m_demoServerController = demoServerController.data();
	if (demoServerController)
	{
		request->setHostName(demoServerController->tileName());
	}

	// deferred: the request may finish while a feature message is handled with the computer controller locked
	connect(request, &DemoServerPinRequest::startDemoClients, this,
			[this, request](const DemoServerPinRequest::DemoClientStarts& demoClientStarts, const QString& pin) {
		QTimer::singleShot(0, this, [this, request = QPointer<DemoServerPinRequest>(request), demoClientStarts, pin]() {
			// cancelled meanwhile
			if (request.isNull() || m_demoServerPinRequest != request)
			{
				return;
			}

			// the status is known: the repeated StartDemoServer no longer asks for it
			{
				QMutexLocker locker(&m_demoServerMutex);
				m_demoServerArguments.remove(argToString(Argument::DemoServerRequestId));
			}
			for (auto demoClientStart : demoClientStarts)
			{
				if (pin.isEmpty() == false)
				{
					demoClientStart.arguments[argToString(Argument::DemoServerCertificatePin)] = pin;
				}
				controlFeature(demoClientStart.featureUid, Operation::Start, demoClientStart.arguments,
							   demoClientStart.computerControllers);
			}
		});
	});

	connect(request, &DemoServerPinRequest::failed, this,
			[this, request, &master, feature](const QString& message, bool stopDemoServer) {
		QTimer::singleShot(0, this, [this, request = QPointer<DemoServerPinRequest>(request), &master, feature, message, stopDemoServer]() {
			if (request.isNull() || m_demoServerPinRequest != request)
			{
				return;
			}
			vCritical() << "demo not started:" << message;

			if (stopDemoServer == false)
			{
				// another master's demo server: leave it running
				setDemoServerActive(false);
				QMutexLocker locker(&m_demoServerMutex);
				m_demoServerControlInterfaces.clear();
			}

			// stops the demo server, resets the mode of the computers and the master's mode (review F6)
			VeyonCore::featureManager().stopFeature(master, feature, master.allComputerControllers());
			master.resetMode(feature.uid());

			auto messageBox = new QMessageBox(QMessageBox::Critical, feature.name(), message, QMessageBox::Ok, master.mainWindow());
			messageBox->setAttribute(Qt::WA_DeleteOnClose);
			messageBox->setTextFormat(Qt::PlainText);
			messageBox->open();
		});
	});

	// asked for again after a reconnect: the repeated StartDemoServer carries the new request id
	connect(request, &DemoServerPinRequest::statusRequested, this, [this, request](const QString& requestId) {
		QTimer::singleShot(0, this, [this, request = QPointer<DemoServerPinRequest>(request), requestId]() {
			if (request.isNull() || m_demoServerPinRequest != request)
			{
				return;
			}
			{
				QMutexLocker locker(&m_demoServerMutex);
				m_demoServerArguments[argToString(Argument::DemoServerRequestId)] = requestId;
			}
			controlDemoServer();
		});
	});

	if (demoServerController)
	{
		const QPointer<ComputerController> controller = demoServerController.data();
		const auto updateConnectionState = [request, controller]() {
			if (controller)
			{
				request->setConnectionState(controller->state(), controller->transportState(),
											controller->connectionSerial(), controller->transportError());
			}
		};
		connect(controller, &ComputerController::stateChanged, request, updateConnectionState);
		connect(controller, &ComputerController::transportStateChanged, request, updateConnectionState);
		updateConnectionState();
	}

	return request;
}



int DemoFeaturePlugin::demoServerPort(const QVariantMap& arguments) const
{
	return arguments.value(argToString(Argument::DemoServerPort), VeyonCore::config().demoServerPort() + VeyonCore::sessionId())
		.toInt();
}



bool DemoFeaturePlugin::isExternalCallerWithEventLoop() const
{
	// the master UI has its own pin request (startFeature()); other callers keep a pin request only if
	// their thread runs an event loop for its lifetime (WebAPI worker thread), unlike veyon-cli, whose
	// demo clients are started by another process and therefore never get the pin
	return VeyonCore::component() != VeyonCore::Component::Master && QThread::currentThread()->loopLevel() > 0;
}



QVariantMap DemoFeaturePlugin::startExternalPinRequest(const QVariantMap& arguments,
													   const ComputerControllerList& computerControllers)
{
	const auto demoServerController = computerControllers.value(0);
	if (computerControllers.size() != 1 || demoServerController.isNull())
	{
		stopExternalPinRequest();
		return arguments;
	}

	// a repeated start of the same demo server keeps its request, i.e. the waiting and started demo
	// clients (review P1)
	{
		QMutexLocker locker(&m_externalPinRequestMutex);
		if (m_externalPinRequest && m_externalPinRequest->thread() == QThread::currentThread() &&
			m_externalDemoServerController.data() == demoServerController.data() &&
			m_externalDemoServerPort == demoServerPort(arguments) && m_externalPinRequest->isFailed() == false)
		{
			return withStatusRequest(arguments, m_externalPinRequest);
		}
	}

	stopExternalPinRequest();

	// lives in the caller's thread, whose event loop runs its timeout and the deferred demo client starts
	auto request = new DemoServerPinRequest(TlsConfiguration::clientMode(VeyonCore::config()));
	request->setHostName(demoServerController->tileName());

	const QPointer<DemoServerPinRequest> requestPointer{request};

	connect(request, &DemoServerPinRequest::startDemoClients, request,
			[this, requestPointer](const DemoServerPinRequest::DemoClientStarts& demoClientStarts, const QString& pin) {
		// deferred: the request may finish while a feature message is handled with the computer controller locked
		QTimer::singleShot(0, requestPointer, [this, requestPointer, demoClientStarts, pin]() {
			// stopped meanwhile (review P2)
			{
				QMutexLocker locker(&m_externalPinRequestMutex);
				if (m_externalPinRequest != requestPointer)
				{
					return;
				}
			}
			{
				QMutexLocker locker(&m_demoServerMutex);
				m_demoServerArguments.remove(argToString(Argument::DemoServerRequestId));
			}
			for (auto demoClientStart : demoClientStarts)
			{
				// demo clients stopped meanwhile are not started (follow-up F1)
				auto& computerControllers = demoClientStart.computerControllers;
				computerControllers.erase(std::remove_if(computerControllers.begin(), computerControllers.end(),
														 [&requestPointer](const ComputerController::Pointer& computerController) {
					return requestPointer->hasStartedDemoClient(computerController) == false;
				}),
										  computerControllers.end());
				if (computerControllers.isEmpty())
				{
					continue;
				}

				// without a pin (plain connection to the demo server host, TLS disabled) a plain demo
				if (pin.isEmpty() == false)
				{
					demoClientStart.arguments[argToString(Argument::DemoServerCertificatePin)] = pin;
				}
				controlDemoClient(demoClientStart.featureUid, Operation::Start, demoClientStart.arguments,
								  demoClientStart.computerControllers, true);
			}
		});
	});

	connect(request, &DemoServerPinRequest::failed, request, [this, requestPointer](const QString& message, bool stopDemoServer) {
		vCritical() << "demo not started:" << message;
		{
			QMutexLocker locker(&m_externalPinRequestMutex);
			if (m_externalPinRequest != requestPointer)
			{
				return;
			}
		}
		stopExternalPinRequest();
		setDemoServerActive(false);
		if (stopDemoServer)
		{
			controlDemoServer();
		}
		QMutexLocker locker(&m_demoServerMutex);
		m_demoServerControlInterfaces.clear();
	});

	connect(request, &DemoServerPinRequest::statusRequested, request, [this](const QString& requestId) {
		{
			QMutexLocker locker(&m_demoServerMutex);
			m_demoServerArguments[argToString(Argument::DemoServerRequestId)] = requestId;
		}
		controlDemoServer();
	});

	const QPointer<ComputerController> controller = demoServerController.data();
	const auto updateConnectionState = [request, controller]() {
		if (controller)
		{
			request->setConnectionState(controller->state(), controller->transportState(),
										controller->connectionSerial(), controller->transportError());
		}
	};
	connect(controller, &ComputerController::stateChanged, request, updateConnectionState);
	connect(controller, &ComputerController::transportStateChanged, request, updateConnectionState);

	{
		QMutexLocker locker(&m_externalPinRequestMutex);
		m_externalPinRequest = request;
		m_externalDemoServerController = controller;
		m_externalDemoServerPort = demoServerPort(arguments);
	}

	const auto demoServerArguments = withStatusRequest(arguments, request);
	// may finish at once (plain connection) and only then the request id must be known by the server
	QMetaObject::invokeMethod(request, updateConnectionState, Qt::QueuedConnection);

	return demoServerArguments;
}



void DemoFeaturePlugin::stopExternalPinRequest(const std::optional<ComputerControllerList>& computerControllers)
{
	QMutexLocker locker(&m_externalPinRequestMutex);
	// a request whose demo server connection is gone ends with any stop (follow-up F2)
	if (computerControllers.has_value() && m_externalDemoServerController &&
		std::none_of(computerControllers->cbegin(), computerControllers->cend(), [this](const ComputerController::Pointer& controller) {
		return controller.data() == m_externalDemoServerController.data();
	}))
	{
		return;
	}
	if (m_externalPinRequest)
	{
		m_externalPinRequest->deleteLater();
	}
	m_externalPinRequest = nullptr;
	m_externalDemoServerController = nullptr;
	m_externalDemoServerPort = 0;
}



bool DemoFeaturePlugin::addExternalDemoClientStart(Feature::Uid featureUid, const QVariantMap& arguments,
												   const ComputerControllerList& computerControllers)
{
	QPointer<DemoServerPinRequest> request;
	{
		QMutexLocker locker(&m_externalPinRequestMutex);
		// demo clients of another demo server are started as requested
		if (m_externalPinRequest.isNull() || demoServerPort(arguments) != m_externalDemoServerPort)
		{
			return false;
		}
		request = m_externalPinRequest.data();
	}

	QMetaObject::invokeMethod(request, [request, featureUid, arguments, computerControllers]() {
		if (request)
		{
			request->addDemoClientStarts({{featureUid, arguments, computerControllers}});
		}
	});

	return true;
}



void DemoFeaturePlugin::cancelDemoServerPinRequest()
{
	delete m_demoServerPinRequest;
	m_demoServerController = nullptr;
}



void DemoFeaturePlugin::addDemoServerStatusReceiver(const MessageContext& messageContext)
{
	if (messageContext.ioDevice() == nullptr)
	{
		return;
	}

	const auto isStaleOrSameReceiver = [&messageContext](const MessageContext& receiver) {
		return receiver.ioDevice() == nullptr || receiver.ioDevice() == messageContext.ioDevice();
	};
	// QList::removeIf() needs Qt 6.1
	m_demoServerStatusReceivers.erase(std::remove_if(m_demoServerStatusReceivers.begin(),
													 m_demoServerStatusReceivers.end(), isStaleOrSameReceiver),
									  m_demoServerStatusReceivers.end());

	if (m_demoServerStatusReceivers.size() >= MaximumDemoServerStatusReceivers)
	{
		m_demoServerStatusReceivers.removeFirst();
	}

	m_demoServerStatusReceivers.append(messageContext);
}



QVariantMap DemoFeaturePlugin::withStatusRequest(QVariantMap demoServerArguments, const DemoServerPinRequest* request)
{
	// every demo client of a demo started with a pin request gets the pin
	demoServerArguments[argToString(Argument::DemoServerPinnedClientsOnly)] = true;

	// only while waiting: the master repeats StartDemoServer every second for the whole demo
	if (request->isReady() == false && request->isFailed() == false)
	{
		demoServerArguments[argToString(Argument::DemoServerRequestId)] = request->requestId();
	}

	return demoServerArguments;
}



bool DemoFeaturePlugin::startDemoServer(VeyonWorkerInterface& worker, const FeatureMessage& message)
{
	// a StartDemoServer queued behind StopDemoServer must not create a new key that nobody serves
	if (m_demoServerStopped)
	{
		return true;
	}

	// the StartDemoServer request arrived over TLS (05-tls.md §8a.1)
	const auto certificateRequested = message.argument(Argument::DemoServerCertificateRequested).toBool();

	auto error = DemoTls::ServerError::None;
	const auto newDemoServer = m_demoServer == nullptr;

	if (m_demoServer == nullptr)
	{
		std::optional<DemoTls::ServerCredentials> credentials;
		if (certificateRequested)
		{
			credentials = DemoTls::generateServerCredentials();
		}

		const auto tlsServerPolicy = DemoTls::serverPolicy(TlsServerPolicy::fromConfiguration(VeyonCore::config()),
														   credentials ? &*credentials : nullptr,
														   message.argument(Argument::DemoServerPinnedClientsOnly).toBool());

		if (certificateRequested && credentials.has_value() == false)
		{
			error = DemoTls::ServerError::KeyGenerationFailed;
		}
		else if (tlsServerPolicy.has_value() == false)
		{
			vCritical() << "not starting demo server without key since TLS is required";
			error = DemoTls::ServerError::TlsRequiredWithoutKey;
		}
		else
		{
			VncServerEndpoint vncServerEndpoint;
			vncServerEndpoint.port = message.argument(Argument::VncServerPort).toInt();
			vncServerEndpoint.localSocketPath = message.argument(Argument::VncServerLocalSocketPath).toString();
			// the demo server worker and veyon-capture-helper are both started by the server
			vncServerEndpoint.expectedParentProcessId = VncServerSocket::parentProcessId();
			m_demoServer = new DemoServer(vncServerEndpoint,
										  Veyon::Crypto::SecureBuffer::fromByteArray(message.argument(Argument::VncServerPassword).toByteArray()),
										  Veyon::Crypto::SecureBuffer::fromByteArray(message.argument(Argument::DemoAccessToken).toByteArray()),
										  m_configuration,
										  *tlsServerPolicy,
										  message.argument(Argument::DemoServerPort).toInt(),
										  this);
			if (m_demoServer->isListening())
			{
				// the key stays in the demo server's listener, only the pin is ever sent
				m_demoServerCertificatePin = credentials ? credentials->pin : QString{};
			}
			else
			{
				delete m_demoServer;
				m_demoServer = nullptr;
				error = DemoTls::ServerError::ListenFailed;
			}
		}
	}
	else if (certificateRequested && m_demoServerCertificatePin.isEmpty())
	{
		error = DemoTls::ServerError::RunningWithoutTls;
	}

	// a master only asks for the status while it waits for it (4.11 masters never do)
	const auto requestId = message.argument(Argument::DemoServerRequestId).toString();
	if (requestId.isEmpty())
	{
		// a new worker (the previous one crashed or was killed) has a new key: tell masters that already
		// know the old one, without a request id, so that they ask again (review D1); only over TLS,
		// which 4.11 masters never use
		if (newDemoServer && certificateRequested && error == DemoTls::ServerError::None &&
			m_demoServerCertificatePin.isEmpty() == false)
		{
			FeatureMessage newKey{m_demoServerFeature.uid(), FeatureCommand::ReportDemoServerStatus};
			newKey.addArgument(Argument::DemoServerCertificatePin, m_demoServerCertificatePin);
			return worker.sendFeatureMessageReply(newKey);
		}
		return true;
	}

	FeatureMessage status{m_demoServerFeature.uid(), FeatureCommand::ReportDemoServerStatus};
	status.addArgument(Argument::DemoServerRequestId, requestId);
	if (error != DemoTls::ServerError::None)
	{
		status.addArgument(Argument::DemoServerError, int(error));
	}
	else if (certificateRequested)
	{
		status.addArgument(Argument::DemoServerCertificatePin, m_demoServerCertificatePin);
	}
	else
	{
		// a 4.11 master or a plain connection: nobody waits for a pin
		return true;
	}

	return worker.sendFeatureMessageReply(status);
}



void DemoFeaturePlugin::startDemoClient(const FeatureMessage& message)
{
	VeyonCore::authenticationCredentials().setToken(
		Veyon::Crypto::SecureBuffer::fromByteArray(message.argument(Argument::DemoAccessToken).toByteArray()));

	if (m_demoClientRefused)
	{
		return;
	}

	const auto demoServerHost = message.argument(Argument::DemoServerHost).toString();
	const auto demoServerPort = message.argument(Argument::DemoServerPort).toInt();
	const auto isFullscreenDemo = message.featureUid() == m_demoClientFullScreenFeature.uid();
	const auto viewport = message.argument(Argument::Viewport).toRect();
	const auto demoServerCertificatePin = message.argument(Argument::DemoServerCertificatePin).toString();

	if (m_demoClient)
	{
		// a demo server that was restarted (e.g. after a crash) has a new key, which the running client
		// refuses, or a plain client was started before the pin was known (review P3): the master sends
		// the (new) pin of the same demo server - never a way back to plain
		if (demoServerCertificatePin.isEmpty() || demoServerCertificatePin == m_demoClientPin ||
			demoServerHost != m_demoClientHost || demoServerPort != m_demoClientPort)
		{
			return;
		}

		// a malformed pin leaves the running client alone (review P6)
		if (DemoTls::clientPolicy(demoServerCertificatePin, TlsConfiguration::clientMode(VeyonCore::config())).has_value() == false)
		{
			vCritical() << "ignoring a malformed certificate pin for demo server" << demoServerHost;
			return;
		}

		vDebug() << "demo server" << demoServerHost << "has a new key - reconnecting";
		delete m_demoClient;
		m_demoClient = nullptr;
	}

	const auto tlsClientPolicy = DemoTls::clientPolicy(demoServerCertificatePin, TlsConfiguration::clientMode(VeyonCore::config()));
	if (tlsClientPolicy.has_value() == false)
	{
		m_demoClientRefused = true;

		QString message;
		if (demoServerCertificatePin.isEmpty())
		{
			vCritical() << "not connecting to demo server" << demoServerHost << "without TLS since TLS is required";
			message = tr("Demo not possible without TLS on %1. Encrypted connections are required by the configuration.")
						  .arg(demoServerHost);
		}
		else
		{
			vCritical() << "not connecting to demo server" << demoServerHost << "with a malformed certificate pin";
			message = tr("The demo can't be shown since the identity of the demo server can't be verified.");
		}

		auto messageBox = new QMessageBox(QMessageBox::Critical, tr("Veyon Demo"), message);
		messageBox->setAttribute(Qt::WA_DeleteOnClose);
		messageBox->setTextFormat(Qt::PlainText);
		messageBox->show();
		VeyonCore::platform().coreFunctions().raiseWindow(messageBox, false);
		return;
	}

	vDebug() << "connecting with master" << demoServerHost << "TLS:" << (demoServerCertificatePin.isEmpty() == false);
	m_demoClient = new DemoClient(demoServerHost, demoServerPort, isFullscreenDemo, viewport, *tlsClientPolicy);
	m_demoClientHost = demoServerHost;
	m_demoClientPort = demoServerPort;
	m_demoClientPin = demoServerCertificatePin;
}


IMPLEMENT_CONFIG_PROXY(DemoConfiguration)
