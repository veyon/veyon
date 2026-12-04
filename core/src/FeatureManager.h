// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QHash>
#include <QObject>

#include "ComputerController.h"
#include "Feature.h"
#include "FeatureProviderInterface.h"
#include "Plugin.h"

class QWidget;

class FeatureWorkerManager;

class VEYON_CORE_EXPORT FeatureManager : public QObject
{
	Q_OBJECT
public:
	explicit FeatureManager(QObject* parent = nullptr);

	const FeatureList& features() const
	{
		return m_features;
	}

	const FeatureList& features(Plugin::Uid pluginUid) const;

	const Feature& feature(Feature::Uid featureUid) const;

	const FeatureList& relatedFeatures(Feature::Uid featureUid) const;

	Feature::Uid metaFeatureUid(Feature::Uid featureUid) const;

	Plugin::Uid pluginUid(Feature::Uid featureUid) const;

	QStringList sensitiveArguments(Feature::Uid featureUid) const
	{
		return m_sensitiveArguments.value(featureUid);
	}

	// arguments of a feature message or controlFeature() call for log output: values of sensitive
	// arguments and all values of features unknown here (e.g. from a newer peer) are redacted
	QString redactedArguments(Feature::Uid featureUid, const QVariantMap& arguments) const;


	// why the feature can't be used with any of the computers (FeatureProviderInterface::unavailableReason()
	// of the first one); empty if there are no computers or at least one of them can be used
	QString unavailableReason(Feature::Uid featureUid, const ComputerControllerList& computerControllers) const;

	// false only if a feature with credential arguments (sensitiveArguments()) was not applied while
	// the credential rule refuses them for one of the computers (UserLogin, 05-tls.md §7, reason:
	// ComputerController::credentialRefusalReason()); other operations a plugin does not handle
	// (e.g. Stop of a feature without stop) are no errors
	bool controlFeature(Feature::Uid featureUid,
						FeatureProviderInterface::Operation operation,
						const QVariantMap& arguments,
						const ComputerControllerList& computerControllers) const;

	void startFeature(VeyonMasterInterface& master,
					  const Feature& feature,
					  const ComputerControllerList& computerControllers) const;
	void stopFeature(VeyonMasterInterface& master,
					 const Feature& feature,
					 const ComputerControllerList& computerControllers) const;

	void handleFeatureMessage(ComputerController::Pointer computerController,
							  const FeatureMessage& message) const;
	void handleFeatureMessage(VeyonServerInterface& server,
							  const MessageContext& messageContext,
							  const FeatureMessage& message) const;
	void handleFeatureMessageFromWorker(VeyonServerInterface& server,
										const FeatureMessage& message) const;
	void handleFeatureMessage(VeyonWorkerInterface& worker, const FeatureMessage& message) const;

	void sendAsyncFeatureMessages(VeyonServerInterface& server, const MessageContext& messageContext) const;

	FeatureUidList activeFeatures(VeyonServerInterface& server) const;

private:
	FeatureList m_features;
	FeatureUidList m_disabledFeaturesUids{};
	QHash<Feature::Uid, QStringList> m_sensitiveArguments{};
	const FeatureList m_emptyFeatureList;
	QObjectList m_pluginObjects;
	FeatureProviderInterfaceList m_featurePluginInterfaces;
	const Feature m_dummyFeature;
};
