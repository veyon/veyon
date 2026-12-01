// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QBuffer>
#include <QtTest>

#include "VariantStream.h"

class VariantStreamTest : public QObject
{
	Q_OBJECT

private Q_SLOTS:
	void readReturnsWrittenValues();
};

// values have to survive the validation pass which read() performs inside a
// QDataStream transaction before actually reading them
void VariantStreamTest::readReturnsWrittenValues()
{
	const QByteArray byteArray(128, 'x');
	const auto string = QStringLiteral("veyon");
	const QVariantMap map{{QStringLiteral("key"), QStringLiteral("value")}};

	QBuffer buffer;
	QVERIFY(buffer.open(QIODevice::ReadWrite));

	VariantStream writeStream(&buffer);
	writeStream.write(42);
	writeStream.write(byteArray);
	writeStream.write(string);
	writeStream.write(map);

	QVERIFY(buffer.seek(0));

	VariantStream readStream(&buffer);
	QCOMPARE(readStream.read().toInt(), 42);
	QCOMPARE(readStream.read().toByteArray(), byteArray);
	QCOMPARE(readStream.read().toString(), string);
	QCOMPARE(readStream.read().toMap(), map);
}

QTEST_MAIN(VariantStreamTest)

#include "VariantStreamTest.moc"
