// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QGuiApplication>
#include <QMutex>
#include <QPointer>

#include "ConfigurationPagePluginInterface.h"
#include "DemoConfiguration.h"
#include "FeatureProviderInterface.h"

#include <optional>

class QScreen;

class DemoServer;
class DemoServerPinRequest;
class DemoClient;

class DemoFeaturePlugin : public QObject, FeatureProviderInterface, PluginInterface, ConfigurationPagePluginInterface
{
	Q_OBJECT
	Q_PLUGIN_METADATA(IID "io.veyon.Veyon.Plugins.Demo")
	Q_INTERFACES(PluginInterface FeatureProviderInterface ConfigurationPagePluginInterface)
public:
	using Token = CryptoCore::PlaintextPassword;

	enum class Argument {
		DemoAccessToken,
		VncServerPort,
		VncServerPassword,
		DemoServerHost,
		DemoServerPort,
		Viewport,
		ViewportX,
		ViewportY,
		ViewportWidth,
		ViewportHeight,
		VncServerPortOffset,
		VncServerLocalSocketPath,
		// "sha256:<hex>" of the SPKI of the demo server's ephemeral key (05-tls.md §8a); public
		DemoServerCertificatePin,
		// set by the server (never taken from the master): the StartDemoServer request arrived over
		// TLS, so the worker creates a key and reports its pin
		DemoServerCertificateRequested,
		DemoServerError,
		// chosen by the master per demo start, echoed with the demo server's status (stale replies)
		DemoServerRequestId,
		// all demo clients of this demo server get its pin (4.12 master, WebAPI): a demo server with
		// a key then refuses plain demo clients (05-tls.md §8a.3); only ever tightens the policy
		DemoServerPinnedClientsOnly,
	};
	Q_ENUM(Argument)

	explicit DemoFeaturePlugin(QObject* parent = nullptr);
	~DemoFeaturePlugin() override = default;

	Plugin::Uid uid() const override
	{
		return Plugin::Uid{QStringLiteral("1b08265b-348f-4978-acaa-45d4f6b90bd9")};
	}

	QVersionNumber version() const override
	{
		return QVersionNumber(1, 1);
	}

	QString name() const override
	{
		return QStringLiteral("Demonstration");
	}

	QString description() const override
	{
		return tr("Give a demonstration by screen broadcasting");
	}

	QString vendor() const override
	{
		return QStringLiteral("Veyon Community");
	}

	QString copyright() const override
	{
		return QStringLiteral("Tobias Junghans");
	}

	const FeatureList& featureList() const override
	{
		return m_features;
	}

	Feature::Uid metaFeature(Feature::Uid featureUid) const override;

	QStringList sensitiveArguments(Feature::Uid featureUid) const override;

	bool controlFeature(Feature::Uid featureUid, Operation operation, const QVariantMap& arguments,
						const ComputerControllerList& computerControllers) override;

	bool startFeature(VeyonMasterInterface& master, const Feature& feature,
					  const ComputerControllerList& computerControllers) override;

	bool stopFeature(VeyonMasterInterface& master, const Feature& feature,
					 const ComputerControllerList& computerControllers) override;

	bool handleFeatureMessage(ComputerController::Pointer computerController, const FeatureMessage& message) override;

	bool handleFeatureMessage(VeyonServerInterface& server,
							  const MessageContext& messageContext,
							  const FeatureMessage& message) override;

	bool handleFeatureMessageFromWorker(VeyonServerInterface& server, const FeatureMessage& message) override;

	bool handleFeatureMessage(VeyonWorkerInterface& worker, const FeatureMessage& message) override;

	bool isFeatureActive(VeyonServerInterface& server, Feature::Uid featureUid) const override;

	ConfigurationPage* createConfigurationPage() override;

private:
	static constexpr auto ScreenSelectionNone = 0;
	static constexpr auto DemoServerControlInterval = 1000;
	static constexpr auto MaximumDemoServerStatusReceivers = 64;
	static constexpr auto MaximumRequestIdLength = 64;


	void addScreen(QScreen* screen);
	void removeScreen(QScreen* screen);

	void updateFeatures();

	QRect viewportFromScreenSelection() const;

	void setDemoServerActive(bool active);
	void controlDemoServer();
	// pinRequested: started by a pin request (with its pin, or plain after a plain connection)
	bool controlDemoClient(Feature::Uid featureUid, Operation operation, const QVariantMap& arguments,
						   const ComputerControllerList& computerControllers, bool pinRequested = false);

	// the request of the running or starting demo server, a new one for another demo server
	DemoServerPinRequest* demoServerPinRequest(VeyonMasterInterface& master, const Feature& feature,
											   const ComputerController::Pointer& demoServerController);
	void cancelDemoServerPinRequest();
	static QVariantMap withStatusRequest(QVariantMap demoServerArguments, const DemoServerPinRequest* request);

	int demoServerPort(const QVariantMap& arguments) const;
	bool isExternalCallerWithEventLoop() const;
	// startedByMaster: the master UI's own pin request (startFeature()), otherwise controlFeature()
	bool controlDemoServerFeature(Operation operation, const QVariantMap& arguments,
								  const ComputerControllerList& computerControllers, bool startedByMaster);
	QVariantMap startExternalPinRequest(const QVariantMap& arguments, const ComputerControllerList& computerControllers);
	// stopped by one of computerControllers (all if not given)
	void stopExternalPinRequest(const std::optional<ComputerControllerList>& computerControllers = std::nullopt);
	bool addExternalDemoClientStart(Feature::Uid featureUid, const QVariantMap& arguments,
									const ComputerControllerList& computerControllers);

	void addDemoServerStatusReceiver(const MessageContext& messageContext);

	bool startDemoServer(VeyonWorkerInterface& worker, const FeatureMessage& message);
	void startDemoClient(const FeatureMessage& message);

	enum class FeatureCommand {
		StartDemoServer,
		StopDemoServer,
		StartDemoClient,
		StopDemoClient,
		// demo server worker → server → master: the certificate pin or why the demo server did not start
		ReportDemoServerStatus,
	};

	const Feature m_demoFeature;
	const Feature m_demoClientFullScreenFeature;
	const Feature m_demoClientWindowFeature;
	const Feature m_shareOwnScreenFullScreenFeature;
	const Feature m_shareOwnScreenWindowFeature;
	const Feature m_shareUserScreenFullScreenFeature;
	const Feature m_shareUserScreenWindowFeature;
	const Feature m_demoServerFeature;
	const FeatureList m_staticFeatures{};
	FeatureList m_features{};

	FeatureList m_screenSelectionFeatures{};
	int m_screenSelection{ScreenSelectionNone};
	QList<QScreen*> m_screens{QGuiApplication::screens()};

	Token m_demoAccessToken;

	DemoConfiguration m_configuration;

	DemoServer* m_demoServer;
	QString m_demoServerCertificatePin;
	// a stopped worker answers no further StartDemoServer (it is about to quit)
	bool m_demoServerStopped{false};
	QPointer<DemoClient> m_demoClient;
	bool m_demoClientRefused{false};
	// what the running demo client was started with: a restarted demo server has a new key, and
	// the master then sends its pin again (05-tls.md §8a.4)
	QString m_demoClientHost;
	int m_demoClientPort{0};
	QString m_demoClientPin;

	// server: the connections of the masters which asked for the demo server's status
	QList<MessageContext> m_demoServerStatusReceivers;

	// master: start of the demo clients waiting for the demo server
	QPointer<DemoServerPinRequest> m_demoServerPinRequest;
	QPointer<ComputerController> m_demoServerController;

	// demo started through controlFeature() by a caller with its own event loop (WebAPI): its pin
	// request lives in the caller's thread (05-tls.md §8a.2, D-5)
	QMutex m_externalPinRequestMutex;
	QPointer<DemoServerPinRequest> m_externalPinRequest;
	QPointer<ComputerController> m_externalDemoServerController;
	int m_externalDemoServerPort{0};

	QMutex m_demoServerMutex;
	ComputerControllerList m_demoServerControlInterfaces{};
	ComputerControllerList m_demoServerClients{};
	QVariantMap m_demoServerArguments{};
	QTimer m_demoServerControlTimer{this};
	bool m_demoServerActive{false};
};
