// SPDX-FileCopyrightText: 2018-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "FileReadThread.h"


FileReadThread::FileReadThread(const QString& fileName, QObject* parent) :
	QObject(parent),
	m_mutex(),
	m_thread(new QThread),
	m_file(nullptr),
	m_currentChunk(),
	m_timer(new QTimer),
	m_fileName(fileName),
	m_chunkReady(false),
	m_filePos(0),
	m_fileSize(0)
{
	m_timer->moveToThread(m_thread);
	m_thread->start();

	connect(m_thread, &QThread::finished, m_timer, &QObject::deleteLater);
	connect(m_thread, &QThread::finished, m_thread, &QObject::deleteLater);
}



FileReadThread::~FileReadThread()
{
	m_thread->quit();
	m_thread->wait();
}



bool FileReadThread::start()
{
	// open the file here so that a failure is reported to the caller, then hand it over to the thread
	auto file = new QFile(m_fileName);
	if (file->open(QFile::ReadOnly) == false)
	{
		delete file;
		return false;
	}

	file->moveToThread(m_thread);
	connect(m_thread, &QThread::finished, file, &QObject::deleteLater);

	m_mutex.lock();
	m_file = file;
	m_filePos = 0;
	m_fileSize = file->size();
	m_mutex.unlock();

	return true;
}



QByteArray FileReadThread::currentChunk()
{
	QMutexLocker lock(&m_mutex);
	return m_currentChunk;
}



void FileReadThread::readNextChunk(qint64 chunkSize)
{
	m_mutex.lock();
	m_chunkReady = false;
	m_mutex.unlock();

	m_timer->singleShot(0, this, [this, chunkSize]() {
		if (m_file)
		{
			const auto chunk = m_file->read(chunkSize);
			m_mutex.lock();
			m_currentChunk = chunk;
			m_chunkReady = true;
			m_filePos = m_file->pos();
			m_mutex.unlock();
		}
	});
}



bool FileReadThread::isChunkReady()
{
	QMutexLocker lock(&m_mutex);
	return m_chunkReady;
}



bool FileReadThread::atEnd()
{
	QMutexLocker lock(&m_mutex);
	return m_filePos >= m_fileSize;
}



int FileReadThread::progress()
{
	QMutexLocker lock(&m_mutex);
	return m_fileSize > 0 ? static_cast<int>(m_filePos * 100 / m_fileSize) : 0;
}
