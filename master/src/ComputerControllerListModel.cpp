// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QPainter>

#include "ComputerControllerListModel.h"
#include "ComputerManager.h"
#include "FeatureManager.h"
#include "TransportStateInfo.h"
#include "UserConfiguration.h"
#include "VeyonMaster.h"
#include "platform/SessionFunctions.h"

void qt_blurImage(QImage& blurImage, qreal radius, bool quality, int transposed);

#if defined(QT_TESTLIB_LIB)
#include <QAbstractItemModelTester>
#endif


ComputerControllerListModel::ComputerControllerListModel(VeyonMaster* masterCore, QObject* parent) :
	ComputerListModel(parent),
	m_master(masterCore),
	m_iconHostOffline(QStringLiteral(":/master/host-offline.png")),
	m_iconHostOnline(QStringLiteral(":/master/host-online.png")),
	m_iconHostNameResolutionFailed(QStringLiteral(":/master/host-dns-error.png")),
	m_iconHostAccessDenied(QStringLiteral(":/master/host-access-denied.png")),
	m_iconHostServiceError(QStringLiteral(":/master/host-service-error.png"))
{
#if defined(QT_TESTLIB_LIB)
	new QAbstractItemModelTester(this, QAbstractItemModelTester::FailureReportingMode::Warning, this);
#endif

	connect(&m_master->computerManager(), &ComputerManager::computerSelectionReset,
			this, &ComputerControllerListModel::reload);
	connect(&m_master->computerManager(), &ComputerManager::computerSelectionChanged,
			this, &ComputerControllerListModel::update);

	updateComputerScreenSize();

	reload();
}



int ComputerControllerListModel::rowCount(const QModelIndex& parent) const
{
	if (parent.isValid())
	{
		return 0;
	}

	return m_computerControllers.count();
}



QVariant ComputerControllerListModel::data(const QModelIndex& index, int role) const
{
	if (index.isValid() == false)
	{
		return {};
	}

	if (index.row() >= m_computerControllers.count())
	{
		vCritical() << "index out of range!";
		return {};
	}

	const auto computerControl = m_computerControllers[index.row()];

	switch (role)
	{
	case Qt::DecorationRole:
		return computerDecorationRole(computerControl);

	case Qt::ToolTipRole:
		return computerToolTipRole(computerControl);

	case Qt::DisplayRole:
		return computerDisplayRole(computerControl);

	case Qt::InitialSortOrderRole:
		return computerSortRole(computerControl);

	case UidRole:
		return uidRoleData(computerControl);

	case StateRole:
		return QVariant::fromValue(computerControl->state());

	case TransportStateRole:
		return QVariant::fromValue(TransportStateInfo::shownState(computerControl->transportState(), computerControl->state()));

	case TransportIconRole:
		return int(TransportStateInfo::icon(TransportStateInfo::shownState(computerControl->transportState(), computerControl->state()),
											computerControl->transportError(),
											computerControl->isOwnServerLoopbackTransport()));

	case UserLoginNameRole:
		return computerControl->userLoginName();

	case FramebufferRole:
		return computerControl->framebuffer();

	case ControlInterfaceRole:
		return QVariant::fromValue(computerControl);

	default:
		break;
	}

	return {};
}



void ComputerControllerListModel::updateComputerScreenSize()
{
	auto ratio = 16.0 / 9.0;

	switch (aspectRatio())
	{
	case AspectRatio::Auto: ratio = averageAspectRatio(); break;
	case AspectRatio::AR16_9: ratio = 16.0 / 9.0; break;
	case AspectRatio::AR16_10: ratio = 16.0 / 10.0; break;
	case AspectRatio::AR3_2: ratio = 3.0 / 2.0; break;
	case AspectRatio::AR4_3: ratio = 4.0 / 3.0; break;
	}

	const QSize newSize{m_master->userConfiguration().monitoringScreenSize(),
						int(m_master->userConfiguration().monitoringScreenSize() / ratio)};

	for (auto& controlInterface : m_computerControllers)
	{
		controlInterface->setScaledFramebufferSize(newSize);
	}

	if (m_computerScreenSize != newSize)
	{
		m_computerScreenSize = newSize;

		for (int i = 0; i < rowCount(); ++i)
		{
			const auto rowIndex = index(i);
			updateScreen(rowIndex);
			Q_EMIT dataChanged(rowIndex, rowIndex, {Qt::SizeHintRole});
		}

		Q_EMIT computerScreenSizeChanged();
	}
}



ComputerController::Pointer ComputerControllerListModel::computerController(const QModelIndex& index) const
{
	if (index.isValid() == false || index.row() >= m_computerControllers.count())
	{
		vCritical() << "invalid ComputerController requested!";
		return ComputerController::Pointer();
	}

	return m_computerControllers[index.row()];
}



void ComputerControllerListModel::reload()
{
	const auto computerList = m_master->computerManager().selectedComputers(QModelIndex());
	const auto previousComputerControllers = m_computerControllers;

	// as in update(): features are stopped on the computers which are no longer selected only
	QHash<DirectoryObject::Uid, Feature::Uid> designatedModeFeatures;
	for (const auto& controlInterface : previousComputerControllers)
	{
		if (computerList.contains(controlInterface->computer()))
		{
			designatedModeFeatures[controlInterface->computer().directoryObjectUid()] = controlInterface->designatedModeFeature();

			controlInterface->disconnect(this);
			controlInterface->disconnect(&m_master->computerManager());
			m_master->computerManager().clearOverlayModelData(controlInterface);
		}
		else
		{
			stopComputerController(controlInterface);
		}
	}

	beginResetModel();

	m_computerControllers.clear();
	m_computerControllers.reserve(computerList.size());

	for (const auto& computer : computerList)
	{
		const auto controlInterface = ComputerController::Pointer::create(computer);
		// the mode of the computer stays active, so it has to be known for the new connection as well
		controlInterface->setDesignatedModeFeature(designatedModeFeatures.value(computer.directoryObjectUid()));
		m_computerControllers.append(controlInterface);
		startComputerController(controlInterface.data());
	}

	endResetModel();
}



void ComputerControllerListModel::update()
{
	const auto newComputerList = m_master->computerManager().selectedComputers(QModelIndex());

	int row = 0;

	for (auto it = m_computerControllers.begin(); it != m_computerControllers.end();) // clazy:exclude=detaching-member
	{
		if (newComputerList.contains((*it)->computer()) == false)
		{
			stopComputerController(*it);

			beginRemoveRows(QModelIndex(), row, row);
			it = m_computerControllers.erase(it);
			endRemoveRows();
		}
		else
		{
			++it;
			++row;
		}
	}

	row = 0;

	for (const auto& computer : newComputerList)
	{
		if (row >= m_computerControllers.count() || m_computerControllers[row]->computer() != computer)
		{
			// a computer which only changed its position in the directory keeps its connection
			auto previousRow = -1;
			for (auto i = row + 1; i < m_computerControllers.count(); ++i)
			{
				if (m_computerControllers[i]->computer() == computer)
				{
					previousRow = i;
					break;
				}
			}

			if (previousRow >= 0)
			{
				beginMoveRows(QModelIndex(), previousRow, previousRow, QModelIndex(), row);
				m_computerControllers.move(previousRow, row);
				endMoveRows();
			}
			else
			{
				beginInsertRows(QModelIndex(), row, row);
				const auto controlInterface = ComputerController::Pointer::create(computer);
				m_computerControllers.insert(row, controlInterface);
				startComputerController(controlInterface.data());
				endInsertRows();
			}
		}

		++row;
	}

	updateComputerScreenSize();
}



QModelIndex ComputerControllerListModel::interfaceIndex(ComputerController* controlInterface) const
{
	return ComputerListModel::index(m_computerControllers.indexOf(controlInterface->weakPointer()), 0);
}



QVariant ComputerControllerListModel::uidRoleData(const ComputerController::Pointer& controlInterface) const
{
	static const QUuid uidRoleNamespace(QStringLiteral("7480c1c0-2b9f-46f1-92a6-0978bbfcd191"));

	switch (uidRoleContent())
	{
	case UidRoleContent::DirectoryObjectUid:
		return controlInterface->computer().directoryObjectUid();
	case UidRoleContent::SessionMetaDataHash:
		if (controlInterface->sessionInfo().metaData.isEmpty())
		{
			return controlInterface->computer().directoryObjectUid();
		}
		return QUuid::createUuidV5(uidRoleNamespace, controlInterface->sessionInfo().metaData);
	}

	return {};
}



void ComputerControllerListModel::updateState(const QModelIndex& index)
{
	Q_EMIT stateChanged(index);
	// the shown transport state depends on the connection state
	Q_EMIT dataChanged(index, index, {Qt::DisplayRole, Qt::DecorationRole, Qt::SizeHintRole, Qt::ToolTipRole, FramebufferRole, TransportStateRole, TransportIconRole});
}



void ComputerControllerListModel::updateTransportState(const QModelIndex& index)
{
	Q_EMIT dataChanged(index, index, {TransportStateRole, TransportIconRole, Qt::DisplayRole, Qt::ToolTipRole});
}



void ComputerControllerListModel::updateAccessControlDetails(const QModelIndex& index)
{
	Q_EMIT dataChanged(index, index, {Qt::ToolTipRole});
}



void ComputerControllerListModel::updateScreen(const QModelIndex& index)
{
	Q_EMIT dataChanged(index, index, {Qt::DecorationRole, FramebufferRole});
}



void ComputerControllerListModel::updateActiveFeatures(const QModelIndex& index)
{
	Q_EMIT dataChanged(index, index, {Qt::ToolTipRole});
	Q_EMIT activeFeaturesChanged(index);
}



void ComputerControllerListModel::updateUser(const QModelIndex& index)
{
	Q_EMIT dataChanged(index, index, {Qt::DisplayRole, Qt::ToolTipRole, Qt::SizeHintRole});

	auto controlInterface = computerController(index);
	if (controlInterface.isNull() == false)
	{
		m_master->computerManager().updateUser(controlInterface);
	}
}



void ComputerControllerListModel::updateSessionInfo(const QModelIndex& index)
{
	if (uidRoleContent() == UidRoleContent::SessionMetaDataHash)
	{
		Q_EMIT dataChanged(index, index, {Qt::ToolTipRole, UidRole});
	}
	else
	{
		Q_EMIT dataChanged(index, index, {Qt::ToolTipRole});
	}

	auto controlInterface = computerController(index);
	if (controlInterface.isNull() == false)
	{
		m_master->computerManager().updateSessionInfo(controlInterface);
	}
}



void ComputerControllerListModel::startComputerController(ComputerController* controlInterface)
{
	controlInterface->start(computerScreenSize(), ComputerController::UpdateMode::Monitoring);

	connect(controlInterface, &ComputerController::framebufferSizeChanged,
			this, &ComputerControllerListModel::updateComputerScreenSize);

	connect(controlInterface, &ComputerController::framebufferUpdated,
			this, [=, this]() { updateScreen(interfaceIndex(controlInterface)); });

	connect(controlInterface, &ComputerController::activeFeaturesChanged,
			this, [=, this]() { updateActiveFeatures(interfaceIndex(controlInterface)); });

	connect(controlInterface, &ComputerController::stateChanged,
			this, [=, this]() { updateState(interfaceIndex(controlInterface)); });

	connect(controlInterface, &ComputerController::transportStateChanged,
			this, [=, this]() { updateTransportState(interfaceIndex(controlInterface)); });

	connect(controlInterface, &ComputerController::userChanged,
			this, [=, this]() { updateUser(interfaceIndex(controlInterface)); });

	connect(controlInterface, &ComputerController::sessionInfoChanged,
			this, [=, this]() { updateSessionInfo(interfaceIndex(controlInterface)); });

	connect(controlInterface, &ComputerController::accessControlDetailsChanged,
			this, [=, this]() { updateAccessControlDetails(interfaceIndex(controlInterface)); });
}



void ComputerControllerListModel::stopComputerController(const ComputerController::Pointer& controlInterface)
{
	m_master->stopAllFeatures({controlInterface});

	controlInterface->disconnect(this);
	controlInterface->disconnect(&m_master->computerManager());

	m_master->computerManager().clearOverlayModelData(controlInterface);
}



double ComputerControllerListModel::averageAspectRatio() const
{
	QSize size{16, 9};

	for (const auto& controlInterface : m_computerControllers)
	{
		const auto currentSize = controlInterface->screenSize();
		if (currentSize.isValid())
		{
			size += currentSize;
		}
	}

	return double(size.width()) / double(size.height());
}



QImage ComputerControllerListModel::scaleAndAlignIcon(const QImage& icon, QSize size) const
{
	const auto scaledIcon = icon.scaled(size.width(), size.height(), Qt::KeepAspectRatio, Qt::SmoothTransformation);

	QImage scaledAndAlignedIcon(size, QImage::Format_ARGB32);
	scaledAndAlignedIcon.fill(Qt::transparent);

	QPainter painter(&scaledAndAlignedIcon);
	painter.drawImage((scaledAndAlignedIcon.width() - scaledIcon.width()) / 2,
					  (scaledAndAlignedIcon.height() - scaledIcon.height()) / 2,
					  scaledIcon);

	return scaledAndAlignedIcon;
}



QImage ComputerControllerListModel::computerDecorationRole(const ComputerController::Pointer& controlInterface) const
{
	switch (controlInterface->state())
	{
	case ComputerController::State::Connected:
	{
		auto image = controlInterface->scaledFramebuffer();
		if (image.isNull() == false)
		{
			switch (visibilityMode())
			{
			case VisibilityMode::Normal:
				return image;
			case VisibilityMode::Blurred:
				qt_blurImage(image, std::max(10, controlInterface->scaledFramebufferSize().width() / 64), false, 0);
				return image;
			case VisibilityMode::Hidden:
				break;
			}
		}

		return scaleAndAlignIcon(m_iconHostOnline, controlInterface->scaledFramebufferSize());
	}

	case ComputerController::State::HostNameResolutionFailed:
		return scaleAndAlignIcon(m_iconHostNameResolutionFailed, controlInterface->scaledFramebufferSize());

	case ComputerController::State::ServerNotRunning:
		return scaleAndAlignIcon(m_iconHostServiceError, controlInterface->scaledFramebufferSize());

	case ComputerController::State::AuthenticationFailed:
		return scaleAndAlignIcon(m_iconHostAccessDenied, controlInterface->scaledFramebufferSize());

	case ComputerController::State::AccessControlFailed:
	case ComputerController::State::TransportSecurityFailed:
		return scaleAndAlignIcon(m_iconHostAccessDenied, controlInterface->scaledFramebufferSize());

	default:
		break;
	}

	return scaleAndAlignIcon(m_iconHostOffline, controlInterface->scaledFramebufferSize());
}



QString ComputerControllerListModel::computerToolTipRole(const ComputerController::Pointer& controlInterface) const
{
	// rich text: every part is escaped, as names, user names and access control details come from the
	// computers, the directory or their users
	const auto state = computerStateDescription(controlInterface).toHtmlEscaped();
	const auto name = tr("Name: %1").arg(controlInterface->tileName()).toHtmlEscaped();
	const auto location = tr("Location: %1").arg(controlInterface->computer().location()).toHtmlEscaped();
	const auto host =
		(controlInterface->computer().hostAddress().isNull() ?
			 tr("Hostname: %1")
				 .arg(controlInterface->computer().hostName().isEmpty() ? QStringLiteral("<%1>").arg(tr("unknown")) : controlInterface->computer().hostName()) :
			 tr("IP address: %1").arg(controlInterface->computer().hostAddress().toString()))
			.toHtmlEscaped();
	const auto user = userInformation(controlInterface).toHtmlEscaped();
	const auto features = activeFeaturesInformation(controlInterface).toHtmlEscaped();
	const auto connection = transportInformation(controlInterface);
	const auto hostAndConnection = connection.isEmpty() ? host : host + QStringLiteral("<br>") + connection;

	if (controlInterface->state() != ComputerController::State::Connected)
	{
		return QStringLiteral("<b>%1</b><br>%2<br>%3<br>%4").arg(state, name, location, hostAndConnection);
	}

	return QStringLiteral("<b>%1</b><br>%2<br>%3<br>%4<br>%5<br>%6").arg(state, name, location, hostAndConnection, features, user);
}



QString ComputerControllerListModel::transportInformation(const ComputerController::Pointer& controlInterface)
{
	return TransportStateInfo::toolTip(TransportStateInfo::shownState(controlInterface->transportState(), controlInterface->state()),
									   controlInterface->transportError())
		.toHtmlEscaped();
}



QString ComputerControllerListModel::computerDisplayRole(const ComputerController::Pointer& controlInterface) const
{
	if (displayRoleContent() != DisplayRoleContent::ComputerName &&
		controlInterface->state() == ComputerController::State::Connected &&
		controlInterface->userLoginName().isEmpty() == false)
	{
		auto user = controlInterface->userFullName();
		if (user.isEmpty())
		{
			user = VeyonCore::stripDomain(controlInterface->userLoginName());
		}

		if (displayRoleContent() == DisplayRoleContent::UserName)
		{
			return user;
		}

		if (displayRoleContent() == DisplayRoleContent::ComputerAndUserName)
		{
			return QStringLiteral("%1 - %2").arg(controlInterface->tileName(), user);
		}

		return QStringLiteral("%1 - %2").arg(user, controlInterface->tileName());
	}

	if (displayRoleContent() != DisplayRoleContent::UserName)
	{
		return controlInterface->tileName();
	}

	return tr("[no user]");
}



QString ComputerControllerListModel::computerSortRole(const ComputerController::Pointer& controlInterface) const
{
	switch (sortOrder())
	{
	case SortOrder::ComputerAndUserName:
		return controlInterface->computer().location() + controlInterface->computerName() +
			controlInterface->computer().hostName() + controlInterface->userLoginName();

	case SortOrder::ComputerName:
		return controlInterface->computer().location() + controlInterface->computerName() +
			controlInterface->computer().hostName();

	case SortOrder::UserName:
		if (controlInterface->userFullName().isEmpty() == false)
		{
			return controlInterface->userFullName();
		}

		return controlInterface->userLoginName();

	case SortOrder::LastPartOfUserName:
		const QStringList parts = controlInterface->userFullName().split(QLatin1Char(' '), Qt::SkipEmptyParts);
		if (parts.isEmpty() == false)
		{
			return parts.constLast();
		}

		return controlInterface->userLoginName();
	}

	return {};
}



QString ComputerControllerListModel::computerStateDescription(const ComputerController::Pointer& controlInterface)
{
	switch (controlInterface->state())
	{
	case ComputerController::State::Connected:
		if (controlInterface->hasValidFramebuffer())
		{
			return tr("Online and connected");
		}
		[[fallthrough]];

	case ComputerController::State::Connecting:
		return tr("Establishing connection");

	case ComputerController::State::HostOffline:
		return tr("Computer offline or switched off");

	case ComputerController::State::HostNameResolutionFailed:
		return tr("Hostname could not be resolved");

	case ComputerController::State::ServerNotRunning:
		return tr("Veyon Server unreachable or not running");

	case ComputerController::State::AuthenticationFailed:
		return tr("Authentication failed or access denied");

	case ComputerController::State::AccessControlFailed:
		return controlInterface->accessControlDetails();

	case ComputerController::State::TransportSecurityFailed:
		return TransportStateInfo::failureText(controlInterface->transportError());

	default:
		break;
	}

	return tr("Disconnected");
}



QString ComputerControllerListModel::userInformation(const ComputerController::Pointer& controlInterface)
{
	if (controlInterface->userLoginName().isEmpty())
	{
		return tr("No user logged on");
	}

	auto user = controlInterface->userLoginName();
	if (controlInterface->userFullName().isEmpty() == false)
	{
		user = QStringLiteral("%1 (%2)").arg(controlInterface->userFullName(), user);
	}

	return tr("Logged on user: %1").arg(user);
}



QString ComputerControllerListModel::activeFeaturesInformation(const ComputerController::Pointer& controlInterface)
{
	QStringList featureNames;
	featureNames.reserve(controlInterface->activeFeatures().size());

	for (const auto& feature : VeyonCore::featureManager().features())
	{
		if (feature.testFlag(Feature::Flag::Master) &&
			feature.displayName().isEmpty() == false &&
			controlInterface->activeFeatures().contains(feature.uid()))
		{
			featureNames.append(feature.displayName());
		}
	}

	if (featureNames.isEmpty())
	{
		return tr("No features active");
	}

	return tr("Active features: %1").arg(featureNames.join(QStringLiteral(", ")));
}
