// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QByteArray>
#include <QDialog>
#include <QPixmap>
#include <QString>

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;

class RemoteFileViewerDialog : public QDialog
{
	Q_OBJECT
public:
	static constexpr double MinScaleFactor = 0.05;
	static constexpr double MaxScaleFactor = 10.0;

	explicit RemoteFileViewerDialog(const QString& fileName,
									const QString& filePath,
									const QByteArray& data,
									qint64 totalSize,
									bool isTruncated,
									QWidget* parent = nullptr);
	~RemoteFileViewerDialog() override = default;

	double scaleFactor() const
	{
		return m_scaleFactor;
	}

	bool isImage() const
	{
		return m_isImage;
	}

	static QString formatFileSize(qint64 size);
	static QString generateHexDump(const QByteArray& data, int maxBytes = 16384);
	static bool isTextData(const QByteArray& data);

Q_SIGNALS:
	void requestFullDownload(const QString& filePath);

private Q_SLOTS:
	void saveFileLocally();
	void zoomIn();
	void zoomOut();
	void zoomReset();
	void fitToWindow();
	void toggleLineWrap(bool checked);

private:
	void setupUi();
	void displayImage(const QImage& image);
	void displayText(const QString& text);
	void displayHex(const QByteArray& data);

	QString m_fileName;
	QString m_filePath;
	QByteArray m_data;
	qint64 m_totalSize = 0;
	bool m_isTruncated = false;

	QLabel* m_titleLabel = nullptr;
	QLabel* m_infoLabel = nullptr;
	QLabel* m_imageLabel = nullptr;
	QScrollArea* m_imageScrollArea = nullptr;
	QPlainTextEdit* m_textEdit = nullptr;
	QPushButton* m_saveButton = nullptr;
	QPushButton* m_downloadFullButton = nullptr;
	QCheckBox* m_wrapCheckBox = nullptr;

	double m_scaleFactor = 1.0;
	QPixmap m_originalPixmap;
	bool m_isImage = false;
};
