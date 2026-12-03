// SPDX-FileCopyrightText: 2026 HaoKaedehara <93122650+HaoKaedehara@users.noreply.github.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QVBoxLayout>

#include "RemoteFileViewerDialog.h"

RemoteFileViewerDialog::RemoteFileViewerDialog(const QString& fileName,
											   const QString& filePath,
											   const QByteArray& data,
											   qint64 totalSize,
											   bool isTruncated,
											   QWidget* parent) :
	QDialog(parent),
	m_fileName(fileName),
	m_filePath(filePath),
	m_data(data),
	m_totalSize(totalSize),
	m_isTruncated(isTruncated)
{
	setWindowTitle(tr("Preview file: %1").arg(m_fileName));
	resize(850, 600);
	setupUi();
}



QString RemoteFileViewerDialog::formatFileSize(qint64 size)
{
	return QLocale().formattedDataSize(qMax(qint64(0), size));
}



bool RemoteFileViewerDialog::isTextData(const QByteArray& data)
{
	return data.contains('\0') == false;
}



QString RemoteFileViewerDialog::generateHexDump(const QByteArray& data, int maxBytes)
{
	QString result;
	const int bytesToDump = qMin(data.size(), maxBytes);
	const int bytesPerLine = 16;

	for (int i = 0; i < bytesToDump; i += bytesPerLine)
	{
		result += QStringLiteral("%1  ").arg(i, 8, 16, QLatin1Char('0'));

		QString hexPart;
		QString asciiPart;

		for (int j = 0; j < bytesPerLine; ++j)
		{
			if (i + j < bytesToDump)
			{
				const auto c = static_cast<unsigned char>(data.at(i + j));
				hexPart += QStringLiteral("%1 ").arg(c, 2, 16, QLatin1Char('0'));
				asciiPart += (c >= 32 && c <= 126) ? QLatin1Char(static_cast<char>(c)) : QLatin1Char('.');
			}
			else
			{
				hexPart += QStringLiteral("   ");
			}

			if (j == 7)
			{
				hexPart += QLatin1Char(' ');
			}
		}

		result += hexPart + QStringLiteral(" |") + asciiPart + QStringLiteral("|\n");
	}

	if (data.size() > maxBytes)
	{
		result += tr("\n... (%1 more bytes truncated)").arg(data.size() - maxBytes);
	}

	return result;
}



void RemoteFileViewerDialog::setupUi()
{
	auto mainLayout = new QVBoxLayout(this);

	auto headerLayout = new QHBoxLayout();
	m_titleLabel = new QLabel(this);
	auto font = m_titleLabel->font();
	font.setBold(true);
	font.setPointSize(font.pointSize() + 1);
	m_titleLabel->setFont(font);
	m_titleLabel->setText(m_fileName);

	m_infoLabel = new QLabel(this);
	m_infoLabel->setText(tr("Path: %1 | Size: %2")
							 .arg(m_filePath, formatFileSize(m_totalSize)));
	m_infoLabel->setStyleSheet(QStringLiteral("color: gray;"));

	headerLayout->addWidget(m_titleLabel);
	headerLayout->addSpacing(10);
	headerLayout->addWidget(m_infoLabel);
	headerLayout->addStretch();
	mainLayout->addLayout(headerLayout);

	QLabel* noticeLabel = nullptr;
	if (m_isTruncated)
	{
		noticeLabel = new QLabel(this);
		noticeLabel->setText(tr("Large file (%1). Showing preview of the first %2. Click \"Download full file...\" to retrieve the complete file.")
								 .arg(formatFileSize(m_totalSize), formatFileSize(m_data.size())));
		noticeLabel->setWordWrap(true);
		noticeLabel->setStyleSheet(QStringLiteral("background-color: #fff3cd; color: #856404; padding: 6px; border-radius: 4px; border: 1px solid #ffeeba;"));
		mainLayout->addWidget(noticeLabel);
	}

	const QString ext = QFileInfo(m_fileName).suffix().toLower();
	static const QStringList imageExtensions = {
		QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
		QStringLiteral("bmp"), QStringLiteral("gif"), QStringLiteral("webp"),
		QStringLiteral("ico"),
	};

	QImage image;
	const bool isImageExtension = imageExtensions.contains(ext);
	if (isImageExtension && image.loadFromData(m_data))
	{
		m_isImage = true;
		m_originalPixmap = QPixmap::fromImage(image);

		auto imageToolbar = new QHBoxLayout();
		auto zoomInBtn = new QPushButton(tr("Zoom in (+)"), this);
		auto zoomOutBtn = new QPushButton(tr("Zoom out (-)"), this);
		auto zoomResetBtn = new QPushButton(tr("100%"), this);
		auto fitBtn = new QPushButton(tr("Fit to window"), this);

		connect(zoomInBtn, &QPushButton::clicked, this, &RemoteFileViewerDialog::zoomIn);
		connect(zoomOutBtn, &QPushButton::clicked, this, &RemoteFileViewerDialog::zoomOut);
		connect(zoomResetBtn, &QPushButton::clicked, this, &RemoteFileViewerDialog::zoomReset);
		connect(fitBtn, &QPushButton::clicked, this, &RemoteFileViewerDialog::fitToWindow);

		imageToolbar->addWidget(zoomInBtn);
		imageToolbar->addWidget(zoomOutBtn);
		imageToolbar->addWidget(zoomResetBtn);
		imageToolbar->addWidget(fitBtn);
		imageToolbar->addStretch();
		mainLayout->addLayout(imageToolbar);

		m_imageScrollArea = new QScrollArea(this);
		m_imageLabel = new QLabel(m_imageScrollArea);
		m_imageLabel->setScaledContents(true);
		m_imageLabel->setPixmap(m_originalPixmap);
		m_imageScrollArea->setWidget(m_imageLabel);
		m_imageScrollArea->setAlignment(Qt::AlignCenter);

		mainLayout->addWidget(m_imageScrollArea, 1);
		displayImage(image);
	}
	else
	{
		auto textToolbar = new QHBoxLayout();
		m_wrapCheckBox = new QCheckBox(tr("Word wrap"), this);
		m_wrapCheckBox->setChecked(true);
		connect(m_wrapCheckBox, &QCheckBox::toggled, this, &RemoteFileViewerDialog::toggleLineWrap);
		textToolbar->addWidget(m_wrapCheckBox);
		textToolbar->addStretch();
		mainLayout->addLayout(textToolbar);

		m_textEdit = new QPlainTextEdit(this);
		m_textEdit->setReadOnly(true);
		m_textEdit->setLineWrapMode(QPlainTextEdit::WidgetWidth);

		auto monoFont = m_textEdit->font();
		monoFont.setFamily(QStringLiteral("Monospace"));
		monoFont.setStyleHint(QFont::Monospace);
		m_textEdit->setFont(monoFont);

		mainLayout->addWidget(m_textEdit, 1);

		if (isImageExtension && m_isTruncated && noticeLabel)
		{
			noticeLabel->setText(tr("Image is too large (%1), so the preview (%2) is truncated and could not be decoded. Click \"Download full file...\" to retrieve it.")
									 .arg(formatFileSize(m_totalSize), formatFileSize(m_data.size())));
		}

		if (isTextData(m_data))
		{
			displayText(QString::fromUtf8(m_data));
		}
		else
		{
			displayHex(m_data);
		}
	}

	auto bottomLayout = new QHBoxLayout();

	m_saveButton = new QPushButton(QApplication::style()->standardIcon(QStyle::SP_DialogSaveButton),
								   tr("Save locally..."), this);
	connect(m_saveButton, &QPushButton::clicked, this, &RemoteFileViewerDialog::saveFileLocally);
	bottomLayout->addWidget(m_saveButton);

	if (m_isTruncated)
	{
		m_downloadFullButton = new QPushButton(QApplication::style()->standardIcon(QStyle::SP_ArrowDown),
											   tr("Download full file..."), this);
		connect(m_downloadFullButton, &QPushButton::clicked, this, [this]() {
			Q_EMIT requestFullDownload(m_filePath);
			close();
		});
		bottomLayout->addWidget(m_downloadFullButton);
	}

	bottomLayout->addStretch();

	auto closeButton = new QPushButton(tr("Close"), this);
	connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
	bottomLayout->addWidget(closeButton);

	mainLayout->addLayout(bottomLayout);
}



void RemoteFileViewerDialog::displayImage(const QImage& image)
{
	m_infoLabel->setText(m_infoLabel->text() + tr(" | Resolution: %1 x %2 px")
												   .arg(image.width())
												   .arg(image.height()));
	zoomReset();
}



void RemoteFileViewerDialog::displayText(const QString& text)
{
	if (m_textEdit)
	{
		m_textEdit->setPlainText(text);
	}
}



void RemoteFileViewerDialog::displayHex(const QByteArray& data)
{
	if (m_textEdit)
	{
		m_textEdit->setPlainText(generateHexDump(data));
	}
	m_infoLabel->setText(m_infoLabel->text() + tr(" | Format: Binary (Hex)"));
}



void RemoteFileViewerDialog::zoomIn()
{
	if (m_imageLabel && m_isImage)
	{
		m_scaleFactor = qBound(MinScaleFactor, m_scaleFactor * 1.25, MaxScaleFactor);
		m_imageLabel->resize((m_originalPixmap.size() * m_scaleFactor).expandedTo(QSize(1, 1)));
	}
}



void RemoteFileViewerDialog::zoomOut()
{
	if (m_imageLabel && m_isImage)
	{
		m_scaleFactor = qBound(MinScaleFactor, m_scaleFactor * 0.8, MaxScaleFactor);
		m_imageLabel->resize((m_originalPixmap.size() * m_scaleFactor).expandedTo(QSize(1, 1)));
	}
}



void RemoteFileViewerDialog::zoomReset()
{
	if (m_imageLabel && m_isImage)
	{
		m_scaleFactor = 1.0;
		m_imageLabel->resize(m_originalPixmap.size());
	}
}



void RemoteFileViewerDialog::fitToWindow()
{
	if (m_imageLabel && m_isImage && m_imageScrollArea)
	{
		const auto areaSize = m_imageScrollArea->viewport()->size();
		const auto pixmapSize = m_originalPixmap.size();
		if (pixmapSize.width() > 0 && pixmapSize.height() > 0)
		{
			const double scaleW = double(areaSize.width()) / pixmapSize.width();
			const double scaleH = double(areaSize.height()) / pixmapSize.height();
			m_scaleFactor = qBound(MinScaleFactor, qMin(scaleW, scaleH), MaxScaleFactor);
			m_imageLabel->resize((pixmapSize * m_scaleFactor).expandedTo(QSize(1, 1)));
		}
	}
}



void RemoteFileViewerDialog::toggleLineWrap(bool checked)
{
	if (m_textEdit)
	{
		m_textEdit->setLineWrapMode(checked ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
	}
}



void RemoteFileViewerDialog::saveFileLocally()
{
	if (m_isTruncated)
	{
		QMessageBox msgBox(QMessageBox::Question,
						   tr("Incomplete preview"),
						   tr("This is only a preview (%1 / %2). Do you want to download the full file instead of saving the truncated preview?")
							   .arg(formatFileSize(m_data.size()), formatFileSize(m_totalSize)),
						   QMessageBox::NoButton,
						   this);
		auto* downloadBtn = msgBox.addButton(tr("Download full file"), QMessageBox::AcceptRole);
		auto* savePreviewBtn = msgBox.addButton(tr("Save preview"), QMessageBox::ActionRole);
		msgBox.addButton(QMessageBox::Cancel);
		msgBox.exec();

		if (msgBox.clickedButton() == downloadBtn)
		{
			Q_EMIT requestFullDownload(m_filePath);
			close();
			return;
		}
		if (msgBox.clickedButton() != savePreviewBtn)
		{
			return;
		}
	}

	const QString savePath = QFileDialog::getSaveFileName(this,
														  tr("Save file locally"),
														  QDir::homePath() + QLatin1Char('/') + m_fileName);
	if (savePath.isEmpty())
	{
		return;
	}

	QFile localFile(savePath);
	if (localFile.open(QIODevice::WriteOnly) == false)
	{
		QMessageBox::critical(this, tr("Save error"),
							  tr("Could not write file \"%1\": %2").arg(savePath, localFile.errorString()));
		return;
	}

	if (localFile.write(m_data) != m_data.size() || localFile.flush() == false)
	{
		QMessageBox::critical(this, tr("Save error"),
							  tr("Could not write complete file \"%1\": %2").arg(savePath, localFile.errorString()));
		return;
	}
	localFile.close();

	QMessageBox::information(this, tr("File saved"),
							 tr("Saved file to:\n%1").arg(savePath));
}
