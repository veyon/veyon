// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QTimer>

#include "FeatureProviderInterface.h"
#include "platform/SessionFunctions.h"

class VEYON_CORE_EXPORT MonitoringMode : public QObject, FeatureProviderInterface, PluginInterface
{
	Q_OBJECT
	Q_INTERFACES(FeatureProviderInterface PluginInterface)
public:
	enum class Argument {
		UserLoginName,
		UserFullName,
		SessionId,
		ScreenInfoList,
		MinimumFramebufferUpdateInterval,
		ApplicationVersion,
		SessionUptime,
		SessionHostName,
		SessionClientAddress,
		SessionClientName,
		SessionMetaData,
		UserIdentity,
		UserIdentificationContextId,
		ForceIdentification,
		ActiveFeaturesList = 0 // for compatibility after migration from FeatureControl
	};
	Q_ENUM(Argument)

	enum class GuestUserIdentityExtensionType {
		None,
		Prefix,
		Suffix,
	};
	Q_ENUM(GuestUserIdentityExtensionType)

	explicit MonitoringMode(QObject* parent = nullptr);

	const Feature& feature() const
	{
		return m_monitoringModeFeature;
	}

	Plugin::Uid uid() const override
	{
		return Plugin::Uid{QStringLiteral("1a6a59b1-c7a1-43cc-bcab-c136a4d91be8")};
	}

	QVersionNumber version() const override
	{
		return QVersionNumber(1, 2);
	}

	QString name() const override
	{
		return QStringLiteral("MonitoringMode");
	}

	QString description() const override
	{
		return tr("Builtin monitoring mode");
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

	void ping(const ComputerControlInterfaceList& computerControlInterfaces);

	void setMinimumFramebufferUpdateInterval(const ComputerControlInterfaceList& computerControlInterfaces,
											 int interval);

	void queryApplicationVersion(const ComputerControlInterfaceList& computerControlInterfaces);

	void queryActiveFeatures(const ComputerControlInterfaceList& computerControlInterfaces);

	void queryUserInfo(const ComputerControlInterfaceList& computerControlInterfaces);

	void querySessionInfo(const ComputerControlInterfaceList& computerControlInterfaces);

	void queryScreens(const ComputerControlInterfaceList& computerControlInterfaces);

	void identifyUser(const ComputerControlInterfaceList& computerControlInterfaces);

	bool controlFeature(Feature::Uid featureUid, Operation operation, const QVariantMap& arguments,
						const ComputerControlInterfaceList& computerControlInterfaces) override;

	bool handleFeatureMessage(ComputerControlInterface::Pointer computerControlInterface,
							  const FeatureMessage& message) override;

	bool handleFeatureMessage(VeyonServerInterface& server,
							  const MessageContext& messageContext,
							  const FeatureMessage& message) override;

	void sendAsyncFeatureMessages(VeyonServerInterface& server, const MessageContext& messageContext) override;

	bool handleFeatureMessageFromWorker(VeyonServerInterface& server, const FeatureMessage& message) override;

	bool handleFeatureMessage(VeyonWorkerInterface& worker, const FeatureMessage& message) override;

private:
	bool sendActiveFeatures(VeyonServerInterface& server, const MessageContext& messageContext);
	bool sendUserInformation(VeyonServerInterface& server, const MessageContext& messageContext);
	bool sendSessionInfo(VeyonServerInterface& server, const MessageContext& messageContext);
	bool sendScreenInfoList(VeyonServerInterface& server, const MessageContext& messageContext);
	void queryUsername();

	static const char* activeFeaturesVersionProperty()
	{
		return "activeFeaturesListVersion";
	}

	static const char* userInfoVersionProperty()
	{
		return "userInfoVersion";
	}

	static const char* sessionInfoVersionProperty()
	{
		return "sessionInfoVersion";
	}

	static const char* screenInfoListVersionProperty()
	{
		return "screenInfoListVersion";
	}

	void updateActiveFeatures();
	void updateUserInfo();
	void updateSessionInfo();
	void updateScreenInfoList();

	QString queryUserIdentity();
	QString sessionUserLoginName();

	enum class FeatureCommand {
		Ping,
		SetMinimumFramebufferUpdateInterval
	};

	static constexpr int ActiveFeaturesUpdateInterval = 250;
	static constexpr int SessionInfoUpdateInterval = 1000;
	static constexpr int UserInfoUpdateRetryInterval = 1000;

	const Feature m_monitoringModeFeature;
	const Feature m_queryApplicationVersionFeature;
	const Feature m_queryActiveFeatures;
	const Feature m_queryUserInfoFeature;
	const Feature m_querySessionInfoFeature;
	const Feature m_queryScreensFeature;
	const Feature m_identifyUserFeature;
	const FeatureList m_features;

	int m_activeFeaturesVersion{0};
	QStringList m_activeFeatures;
	QTimer m_activeFeaturesUpdateTimer;

	QReadWriteLock m_userDataLock;
	QString m_userLoginName;
	QString m_userFullName;
	QAtomicInt m_userInfoVersion{0};

	QVariantList m_screenInfoList;
	int m_screenInfoListVersion{0};

	Veyon::Platform::SessionFunctions::SessionMetaDataContent m_sessionMetaDataContent;
	QString m_sessionMetaDataEnvironmentVariable;
	QString m_sessionMetaDataRegistryKey;

	QReadWriteLock m_sessionInfoLock;
	Veyon::Platform::SessionFunctions::SessionInfo m_sessionInfo{};
	QAtomicInt m_sessionInfoVersion = 0;
	QTimer m_sessionInfoUpdateTimer;

	QMap<QUuid, MessageContext> m_userIdentificationContexts; // unused, kept for binary compatibility
	GuestUserIdentityExtensionType m_guestUserIdentityExtensionType;
	QString m_guestUserIdentityExtensionValue;
};
