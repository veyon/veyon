// SPDX-FileCopyrightText: 2020-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QElapsedTimer>
#include <QSize>
#include <QtConcurrent>

#include "ComputerController.h"

class ComputerController;
class QTimer;

class WebApiConnection
{
public:
	WebApiConnection(const QString& hostAddress);
	~WebApiConnection();

	ComputerController::Pointer controlInterface() const
	{
		return m_controlInterface;
	}

	void lock()
	{
		m_controlInterface->lock();
	}

	void unlock()
	{
		m_controlInterface->unlock();
	}

	QTimer* idleTimer() const
	{
		return m_idleTimer;
	}

	QTimer* lifetimeTimer() const
	{
		return m_lifetimeTimer;
	}

	QSize scaledFramebufferSize(int width, int height) const;

	// Whether an image of the given size is scaled and encoded for a framebuffer of the given size: the
	// size comes from the request and decides how much memory and time one request takes.
	static bool isFramebufferSizeAllowed(QSize size, QSize framebufferSize)
	{
		if (size.isEmpty())
		{
			// the framebuffer as it is
			return true;
		}

		const auto pixelCount = [](QSize s) {
			return qint64(s.width()) * s.height();
		};

		return size.width() <= qMax(framebufferSize.width(), MaximumImageDimension) &&
			size.height() <= qMax(framebufferSize.height(), MaximumImageDimension) &&
			pixelCount(size) <= qMax(pixelCount(framebufferSize), MaximumScaledImagePixelCount);
	}

	QByteArray encodedFramebufferData(QSize size, const QByteArray& format, int compression, int quality);

	const QString& framebufferEncodingError() const
	{
		return m_encodingError;
	}

private:
	void runFramebufferEncoder();

	ComputerController::Pointer m_controlInterface;
	QTimer* m_idleTimer{nullptr};
	QTimer* m_lifetimeTimer{nullptr};

	QByteArray m_imageFormat{};
	int m_imageQuality{0};
	int m_imageCompression{0};
	QSize m_imageSize{};

	struct EncodingResult
	{
		QByteArray imageData{};
		QString errorString{};
		qint64 timestamp{QDateTime::currentMSecsSinceEpoch()};

		bool expired() const
		{
			static constexpr auto MaxAge = 1000;

			return QDateTime::currentMSecsSinceEpoch() - timestamp > MaxAge;
		}
	};

	static constexpr auto MinimumPreencodeInterval = 10;
	static constexpr int MaximumImageDimension = 8192;
	// 7680x4320, unless the framebuffer itself is larger
	static constexpr qint64 MaximumScaledImagePixelCount = 7680 * 4320;

	// context of the timers that encode the next image in advance, so that none of them outlives the
	// connection (the controller may: other users can hold a reference to it)
	QObject m_preencodeContext;

	QFuture<EncodingResult> m_framebufferEncoder;
	QString m_encodingError;

	QElapsedTimer m_lastFramebufferRequestTimer;
	qint64 m_lastFramebufferRequestInterval{0};
	QAtomicInteger<qint64> m_framebufferEncodingTime{0};
};
