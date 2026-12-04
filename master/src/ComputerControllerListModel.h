// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QAbstractListModel>
#include <QImage>

#include "ComputerController.h"
#include "ComputerListModel.h"

class VeyonMaster;

class ComputerControllerListModel : public ComputerListModel
{
	Q_OBJECT
public:
	explicit ComputerControllerListModel(VeyonMaster* masterCore, QObject* parent = nullptr);

	int rowCount(const QModelIndex& parent = QModelIndex()) const override;

	QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;

	void updateComputerScreenSize();

	QSize computerScreenSize() const
	{
		return m_computerScreenSize;
	}

	const ComputerControllerList& computerControllers() const
	{
		return m_computerControllers;
	}

	ComputerController::Pointer computerController(const QModelIndex& index) const;

	void reload();

Q_SIGNALS:
	void stateChanged(QModelIndex);
	void activeFeaturesChanged(QModelIndex);
	void computerScreenSizeChanged();

private:
	void update();

	QModelIndex interfaceIndex(ComputerController* controlInterface) const;
	QVariant uidRoleData(const ComputerController::Pointer& controlInterface) const;

	void updateState(const QModelIndex& index);
	void updateTransportState(const QModelIndex& index);
	void updateAccessControlDetails(const QModelIndex& index);
	void updateScreen(const QModelIndex& index);
	void updateActiveFeatures(const QModelIndex& index);
	void updateUser(const QModelIndex& index);
	void updateSessionInfo(const QModelIndex& index);

	void startComputerController(ComputerController* controlInterface);
	void stopComputerController(const ComputerController::Pointer& controlInterface);

	double averageAspectRatio() const;

	QImage scaleAndAlignIcon(const QImage& icon, QSize size) const;
	QImage computerDecorationRole(const ComputerController::Pointer& controlInterface) const;
	QString computerToolTipRole(const ComputerController::Pointer& controlInterface) const;
	QString computerDisplayRole(const ComputerController::Pointer& controlInterface) const;
	static QString transportInformation(const ComputerController::Pointer& controlInterface);
	QString computerSortRole(const ComputerController::Pointer& controlInterface) const;
	static QString computerStateDescription(const ComputerController::Pointer& controlInterface);
	static QString userInformation(const ComputerController::Pointer& controlInterface);
	static QString activeFeaturesInformation(const ComputerController::Pointer& controlInterface);

	VeyonMaster* m_master;

	QImage m_iconHostOffline;
	QImage m_iconHostOnline;
	QImage m_iconHostNameResolutionFailed;
	QImage m_iconHostAccessDenied;
	QImage m_iconHostServiceError;

	QSize m_computerScreenSize{};

	ComputerControllerList m_computerControllers{};
};
