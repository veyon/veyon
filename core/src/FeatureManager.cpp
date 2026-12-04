// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ComputerController.h"
#include "FeatureManager.h"
#include "FeatureMessage.h"
#include "FeatureWorkerManager.h"
#include "Logger.h"
#include "PluginInterface.h"
#include "PluginManager.h"
#include "VeyonConfiguration.h"
#include "VeyonServerInterface.h"

#include <algorithm>

Q_DECLARE_METATYPE(Feature)
Q_DECLARE_METATYPE(FeatureMessage)

// clazy:excludeall=reserve-candidates

FeatureManager::FeatureManager(QObject* parent) :
	QObject(parent),
	m_features(),
	m_emptyFeatureList(),
	m_pluginObjects(),
	m_dummyFeature()
{
	qRegisterMetaType<Feature>();
	qRegisterMetaType<FeatureMessage>();

	for (const auto& pluginObject : std::as_const(VeyonCore::pluginManager().pluginObjects()))
	{
		auto featurePluginInterface = qobject_cast<FeatureProviderInterface*>(pluginObject);

		if (featurePluginInterface)
		{
			m_pluginObjects += pluginObject;
			m_featurePluginInterfaces += featurePluginInterface;

			m_features += featurePluginInterface->featureList();

			for (const auto& feature : featurePluginInterface->featureList())
			{
				const auto sensitiveArguments = featurePluginInterface->sensitiveArguments(feature.uid());
				if (sensitiveArguments.isEmpty() == false)
				{
					m_sensitiveArguments[feature.uid()] = sensitiveArguments;
				}
			}
		}
	}

	const auto disabledFeatures = VeyonCore::config().disabledFeatures();
	m_disabledFeaturesUids.reserve(disabledFeatures.count());
	for (const auto& disabledFeature : disabledFeatures)
	{
		m_disabledFeaturesUids.append(Plugin::Uid{disabledFeature});
	}
}



const FeatureList& FeatureManager::features(Plugin::Uid pluginUid) const
{
	for (auto pluginObject : m_pluginObjects)
	{
		auto pluginInterface = qobject_cast<PluginInterface*>(pluginObject);
		auto featurePluginInterface = qobject_cast<FeatureProviderInterface*>(pluginObject);

		if (pluginInterface && featurePluginInterface && pluginInterface->uid() == pluginUid)
		{
			return featurePluginInterface->featureList();
		}
	}

	return m_emptyFeatureList;
}



const Feature& FeatureManager::feature(Feature::Uid featureUid) const
{
	for (const auto& featureInterface : m_featurePluginInterfaces)
	{
		for (const auto& feature : featureInterface->featureList())
		{
			if (feature.uid() == featureUid)
			{
				return feature;
			}
		}
	}

	return m_dummyFeature;
}



const FeatureList& FeatureManager::relatedFeatures(Feature::Uid featureUid) const
{
	return features(pluginUid(featureUid));
}



Feature::Uid FeatureManager::metaFeatureUid(Feature::Uid featureUid) const
{
	for (const auto& featureInterface : m_featurePluginInterfaces)
	{
		for (const auto& feature : featureInterface->featureList())
		{
			if (feature.uid() == featureUid)
			{
				return featureInterface->metaFeature(featureUid);
			}
		}
	}

	return {};
}



Plugin::Uid FeatureManager::pluginUid(Feature::Uid featureUid) const
{
	for (auto pluginObject : m_pluginObjects)
	{
		auto pluginInterface = qobject_cast<PluginInterface*>(pluginObject);
		auto featurePluginInterface = qobject_cast<FeatureProviderInterface*>(pluginObject);

		if (pluginInterface && featurePluginInterface &&
			std::find_if(featurePluginInterface->featureList().begin(),
						 featurePluginInterface->featureList().end(),
						 [&featureUid](const Feature& feature) { return feature.uid() == featureUid; }) != featurePluginInterface->featureList().end())
		{
			return pluginInterface->uid();
		}
	}

	return {};
}



QString FeatureManager::redactedArguments(Feature::Uid featureUid, const QVariantMap& arguments) const
{
	if (feature(featureUid).isValid() == false)
	{
		return Logger::redacted(arguments, arguments.keys());
	}

	return Logger::redacted(arguments, sensitiveArguments(featureUid));
}



bool FeatureManager::controlFeature(Feature::Uid featureUid,
									FeatureProviderInterface::Operation operation,
									const QVariantMap& arguments,
									const ComputerControllerList& computerControllers) const
{
	vDebug() << featureUid << operation << qUtf8Printable(redactedArguments(featureUid, arguments));

	// plugins that don't provide the feature return false
	bool handled = false;
	for (auto featureInterface : std::as_const(m_featurePluginInterfaces))
	{
		handled |= featureInterface->controlFeature(featureUid, operation, arguments, computerControllers);
	}

	if (handled || sensitiveArguments(featureUid).isEmpty())
	{
		return true;
	}

	return std::none_of(computerControllers.cbegin(), computerControllers.cend(),
						[](const ComputerController::Pointer& computerController) {
		return computerController->credentialRefusalReason().isEmpty() == false;
	});
}



QString FeatureManager::unavailableReason(Feature::Uid featureUid, const ComputerControllerList& computerControllers) const
{
	QString firstReason;

	for (const auto& computerController : computerControllers)
	{
		QString reason;
		for (auto featureInterface : std::as_const(m_featurePluginInterfaces))
		{
			reason = featureInterface->unavailableReason(featureUid, computerController);
			if (reason.isEmpty() == false)
			{
				break;
			}
		}

		if (reason.isEmpty())
		{
			return {};
		}

		if (firstReason.isEmpty())
		{
			firstReason = reason;
		}
	}

	return firstReason;
}



void FeatureManager::startFeature(VeyonMasterInterface& master,
								  const Feature& feature,
								  const ComputerControllerList& computerControllers) const
{
	vDebug() << computerControllers << feature.name();

	for (auto featureInterface : std::as_const(m_featurePluginInterfaces))
	{
		featureInterface->startFeature(master, feature, computerControllers);
	}

	if (feature.testFlag(Feature::Flag::Mode))
	{
		for (const auto& controlInterface : computerControllers)
		{
			controlInterface->setDesignatedModeFeature(feature.uid());
		}
	}
}



void FeatureManager::stopFeature(VeyonMasterInterface& master,
								 const Feature& feature,
								 const ComputerControllerList& computerControllers) const
{
	vDebug() << computerControllers << feature.name();

	for (const auto& featureInterface : std::as_const(m_featurePluginInterfaces))
	{
		featureInterface->stopFeature(master, feature, computerControllers);
	}

	for (const auto& controlInterface : computerControllers)
	{
		if (controlInterface->designatedModeFeature() == feature.uid())
		{
			controlInterface->setDesignatedModeFeature(Feature::Uid());
		}
	}
}



void FeatureManager::handleFeatureMessage(ComputerController::Pointer computerController,
										  const FeatureMessage& message) const
{
	vDebug() << computerController << message;

	for (const auto& featureInterface : std::as_const(m_featurePluginInterfaces))
	{
		featureInterface->handleFeatureMessage(computerController, message);
	}
}



void FeatureManager::handleFeatureMessage(VeyonServerInterface& server,
										  const MessageContext& messageContext,
										  const FeatureMessage& message) const
{
	vDebug() << "[SERVER]" << message;

	if (m_disabledFeaturesUids.contains(message.featureUid()))
	{
		vWarning() << "ignoring message as feature" << message.featureUid() << "is disabled by configuration!";
		return;
	}

	for (const auto& featureInterface : std::as_const(m_featurePluginInterfaces))
	{
		featureInterface->handleFeatureMessage(server, messageContext, message);
	}
}



void FeatureManager::handleFeatureMessageFromWorker(VeyonServerInterface& server,
													const FeatureMessage& message) const
{
	vDebug() << "[FROM WORKER]" << message;

	if (m_disabledFeaturesUids.contains(message.featureUid()))
	{
		vWarning() << "ignoring message as feature" << message.featureUid() << "is disabled by configuration!";
		return;
	}

	for (const auto& featureInterface : std::as_const(m_featurePluginInterfaces))
	{
		featureInterface->handleFeatureMessageFromWorker(server, message);
	}
}



void FeatureManager::handleFeatureMessage(VeyonWorkerInterface& worker, const FeatureMessage& message) const
{
	vDebug() << "[WORKER]" << message;

	for (const auto& featureInterface : std::as_const(m_featurePluginInterfaces))
	{
		featureInterface->handleFeatureMessage(worker, message);
	}
}



void FeatureManager::sendAsyncFeatureMessages(VeyonServerInterface& server,
											  const MessageContext& messageContext) const
{

	for (const auto& featureInterface : std::as_const(m_featurePluginInterfaces))
	{
		featureInterface->sendAsyncFeatureMessages(server, messageContext);
	}
}



FeatureUidList FeatureManager::activeFeatures(VeyonServerInterface& server) const
{
	FeatureUidList features;

	for (const auto& featureInterface : std::as_const(m_featurePluginInterfaces))
	{
		for (const auto& feature : featureInterface->featureList())
		{
			if (featureInterface->isFeatureActive(server, feature.uid()) ||
				server.featureWorkerManager().isWorkerRunning(feature.uid()))
			{
				features.append(feature.uid());
			}
		}
	}

	return features;
}
