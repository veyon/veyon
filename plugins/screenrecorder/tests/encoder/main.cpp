// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test harness for VideoEncoder: renders a synthetic "screen" and feeds it to the encoder in the
// way the recording session does (frames only when the content changes, keep-alive otherwise).
//
// usage: videoencodertest <ffmpeg> <output.mp4> <width> <height> <fps> <seconds> [mode]
//   mode: "active" (content changes all the time), "idle" (static screen), "mixed" (default)

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QPainter>
#include <QThread>
#include <QTimer>

#include "VideoEncoder.h"

int main(int argc, char** argv)
{
	qputenv("QT_QPA_PLATFORM", "offscreen");
	QGuiApplication app(argc, argv);
	const auto args = app.arguments();
	if (args.size() < 7)
	{
		qCritical("usage: videoencodertest <ffmpeg> <output.mp4> <width> <height> <fps> <seconds> [mode]");
		return 2;
	}

	VideoEncoder::Settings settings;
	settings.ffmpegPath = args[1];
	settings.outputFile = args[2];
	settings.frameSize = QSize(args[3].toInt(), args[4].toInt());
	settings.frameRate = args[5].toInt();
	settings.maximumVideoWidth = 1920;
	settings.encoderArguments = QProcess::splitCommand(QStringLiteral("-c:v libx264 -preset veryfast -crf 28"));
	const auto duration = args[6].toInt() * 1000;
	const auto mode = args.value(7, QStringLiteral("mixed"));

	QThread thread;
	thread.start();

	auto pendingFrames = VideoEncoder::PendingFrameCounter::create(0);
	auto encoder = new VideoEncoder(settings, pendingFrames);
	encoder->moveToThread(&thread);

	int exitCode = 1;
	QObject::connect(encoder, &VideoEncoder::finished, &app, [&](bool success, const QString& details) {
		qInfo().noquote() << "finished:" << (success ? "OK" : "FAILED") << details;
		exitCode = success ? 0 : 1;
		app.quit();
	});

	QMetaObject::invokeMethod(encoder, [encoder]() { encoder->start(); });

	QElapsedTimer elapsed;
	elapsed.start();
	QElapsedTimer sinceLastFrame;
	int framesSent = 0;
	int counter = 0;

	QImage screen(settings.frameSize, QImage::Format_RGB32);

	QTimer timer;
	QObject::connect(&timer, &QTimer::timeout, &app, [&]() {
		const auto t = elapsed.elapsed();
		const auto finished = t >= duration;

		// "mixed": active during the first and last third, idle in between
		const auto active = mode == QStringLiteral("active") ||
			(mode == QStringLiteral("mixed") && (t < duration / 3 || t > duration * 2 / 3));
		const auto changed = active || framesSent == 0;

		if (changed)
		{
			++counter;
			QPainter painter(&screen);
			painter.fillRect(screen.rect(), QColor(40, 60, 90));
			painter.setPen(Qt::white);
			auto font = painter.font();
			font.setPixelSize(qMax(12, screen.height() / 8));
			painter.setFont(font);
			painter.drawText(screen.rect(), Qt::AlignCenter,
							 QStringLiteral("t=%1 ms  #%2").arg(t).arg(counter));
			painter.fillRect((counter * 13) % qMax(1, screen.width() - 50), screen.height() - 60, 50, 50, Qt::red);
		}

		if (changed || finished || sinceLastFrame.isValid() == false || sinceLastFrame.elapsed() >= 1000)
		{
			if (pendingFrames->loadRelaxed() < 3)
			{
				pendingFrames->ref();
				++framesSent;
				sinceLastFrame.restart();
				const auto frame = screen.copy();
				QMetaObject::invokeMethod(encoder, [encoder, frame]() { encoder->writeFrame(frame); });
			}
		}

		if (finished)
		{
			timer.stop();
			qInfo() << "frames sent:" << framesSent << "elapsed:" << elapsed.elapsed() << "ms";
			QMetaObject::invokeMethod(encoder, [encoder]() { encoder->finish(); });
		}
	});
	timer.start(1000 / settings.frameRate);

	app.exec();

	QMetaObject::invokeMethod(encoder, [encoder]() { delete encoder; }, Qt::BlockingQueuedConnection);
	thread.quit();
	thread.wait();

	return exitCode;
}
