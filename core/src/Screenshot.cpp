// SPDX-FileCopyrightText: 2010-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QMetaEnum>
#include <QPainter>
#include <QRegularExpression>

#include "Computer.h"
#include "ComputerController.h"
#include "Paths.h"
#include "Screenshot.h"
#include "VeyonConfiguration.h"
#include "platform/FilesystemFunctions.h"
#include "platform/Platform.h"

Screenshot::Screenshot(const QString& fileName, QObject* parent) :
	QObject(parent),
	m_fileName(fileName),
	m_image()
{
	if (!m_fileName.isEmpty() && QFileInfo(m_fileName).isFile())
	{
		m_image.load(m_fileName);
	}
}



bool Screenshot::take(const ComputerController::Pointer& computerController)
{
	// nothing to save for a computer which is not connected (no empty file either)
	const auto framebuffer = computerController->framebuffer();
	if (framebuffer.isNull())
	{
		vWarning() << "no screen content of" << computerController->computer().hostName() << "available";
		return false;
	}

	auto userLogin = computerController->userLoginName();
	if (userLogin.isEmpty())
	{
		userLogin = tr("unknown");
	}

	const auto dir = VeyonCore::paths().screenshotDirectoryPath();

	if (VeyonCore::paths().ensurePathExists(dir) == false)
	{
		const auto msg = tr("Could not take a screenshot as directory %1 doesn't exist and couldn't be created.").arg(dir);
		vCritical() << msg.toUtf8().constData();
		if (qobject_cast<QApplication*>(QCoreApplication::instance()))
		{
			QMessageBox::critical(nullptr, tr("Screenshot"), msg);
		}

		return false;
	}

	// construct filename
	m_fileName = dir + QDir::separator() + constructFileName(userLogin, computerController->computer().hostName());

	QFile outputFile(m_fileName);
	if (VeyonCore::platform().filesystemFunctions().openFileSafely(
			&outputFile,
			QFile::WriteOnly | QFile::Truncate,
			QFile::ReadOwner | QFile::WriteOwner) == false)
	{
		const auto msg = tr("Could not open screenshot file %1 for writing.").arg(m_fileName);
		vCritical() << msg.toUtf8().constData();
		if (qobject_cast<QApplication*>(QCoreApplication::instance()))
		{
			QMessageBox::critical(nullptr, tr("Screenshot"), msg);
		}

		return false;
	}

	// construct caption
	auto user = userLogin;
	if (computerController->userFullName().isEmpty() == false)
	{
		user = QStringLiteral("%1 (%2)").arg(userLogin, computerController->userFullName());
	}

	const auto host = computerController->computer().hostName();
	const auto date = QDate::currentDate().toString(Qt::ISODate);
	const auto time = QTime::currentTime().toString(Qt::ISODate);

	const auto caption = QStringLiteral("%1@%2 %3 %4").arg(user, host, date, time);

	m_image = framebuffer;

	QPixmap icon(QStringLiteral(":/core/icon16.png"));

	QPainter painter(&m_image);

	auto font = painter.font();
	font.setPointSize(14);
	font.setBold(true);
	painter.setFont(font);

	const QFontMetrics fontMetrics(painter.font());
	const auto captionWidth = fontMetrics.horizontalAdvance(caption);
	const auto captionHeight = fontMetrics.boundingRect(caption).height();

	const auto MARGIN = 14;
	const auto PADDING = 7;
	const QRect rect{MARGIN,
					 m_image.height() - MARGIN - 2 * PADDING - captionHeight,
					 4 * PADDING + captionWidth + icon.width(),
					 2 * PADDING + captionHeight};
	const auto iconX = rect.x() + PADDING + 1;
	const auto iconY = rect.y() + (rect.height() - icon.height()) / 2;
	const auto textX = iconX + icon.width() + PADDING;
	const auto textY = rect.y() + PADDING + fontMetrics.ascent();

	painter.fillRect(rect, QColor(255, 255, 255, 160));
	painter.drawPixmap(iconX, iconY, icon);
	painter.drawText(textX, textY, caption);

	m_image.setText(metaDataKey(MetaData::User), user);
	m_image.setText(metaDataKey(MetaData::Host), host);
	m_image.setText(metaDataKey(MetaData::Date), date);
	m_image.setText(metaDataKey(MetaData::Time), time);

	const auto saved = m_image.save(&outputFile, "PNG", 50);
	if (saved == false)
	{
		// no empty or incomplete file in the list of screenshots
		vCritical() << "could not write screenshot file" << m_fileName;
		outputFile.close();
		// the file has been opened by its descriptor, so the QFile object does not know its name
		QFile::remove(m_fileName);
	}

	Q_EMIT VeyonCore::paths().screenshotDirectoryModified();

	return saved;
}



QString Screenshot::constructFileName(const QString& user, const QString& hostAddress,
									  QDate date, QTime time)
{
	static const QRegularExpression nonAllowedCharsRX{QStringLiteral("[^a-z0-9.]")};
	const auto userSimplified = VeyonCore::stripDomain(user).toLower().remove(nonAllowedCharsRX);

	return QStringLiteral("%1_%2_%3_%4.png").arg(userSimplified, hostAddress, date.toString(Qt::ISODate), time.toString(Qt::ISODate)).replace(QLatin1Char(':'), QLatin1Char('-'));
}



QString Screenshot::user() const
{
	return property(metaDataKey(MetaData::User), 0);
}



QString Screenshot::host() const
{
	return property(metaDataKey(MetaData::Host), 1);
}



QString Screenshot::date() const
{
	return QLocale::system().toString(QDate::fromString(property(metaDataKey(MetaData::Date), 2), Qt::ISODate), // Flawfinder: ignore
									  QLocale::ShortFormat);
}



QString Screenshot::time() const
{
	return property(metaDataKey(MetaData::Time), 3).section(QLatin1Char('.'), 0, 0).replace(QLatin1Char('-'), QLatin1Char(':'));
}



QString Screenshot::metaDataKey(MetaData key)
{
	return QLatin1String(QMetaEnum::fromType<MetaData>().valueToKey(static_cast<int>(key)));
}



QString Screenshot::property(const QString& key, int section) const
{
	const auto embeddedProperty = m_image.text(key);
	if (embeddedProperty.isEmpty())
	{
		return fileNameSection(section);
	}

	return embeddedProperty;
}



QString Screenshot::fileNameSection(int n) const
{
	return QFileInfo(fileName()).fileName().section(QLatin1Char('_'), n, n);
}
