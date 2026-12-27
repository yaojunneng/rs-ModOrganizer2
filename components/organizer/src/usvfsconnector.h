/*
Copyright (C) 2015 Sebastian Herbord. All rights reserved.

This file is part of Mod Organizer.

Mod Organizer is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Mod Organizer is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Mod Organizer.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef USVFSCONNECTOR_H
#define USVFSCONNECTOR_H

#include "envdump.h"
#include "executableinfo.h"
#include <QDebug>
#include <QFile>
#include <QList>
#include <QString>
#include <QThread>
#include <atomic>
#include <exception>
#include <mutex>
#include <thread>
#include <filemapping.h>
#include <log.h>
#include <usvfsparameters.h>

class LogWorker : public QThread
{

  Q_OBJECT

public:
  LogWorker();
  ~LogWorker();

public slots:

  void process();
  void exit();

signals:

  void outputLog(const QString& message);
  void finished();

private:
  std::string m_Buffer;
  bool m_QuitRequested;
  QFile m_LogFile;
};

class UsvfsConnectorException : public std::exception
{

public:
  UsvfsConnectorException(const QString& text)
      : std::exception(), m_Message(text.toLocal8Bit())
  {}

  virtual const char* what() const throw() { return m_Message.constData(); }

private:
  QByteArray m_Message;
};

class UsvfsConnector : public QObject
{

  Q_OBJECT

public:
  UsvfsConnector();
  ~UsvfsConnector();

  void updateMapping(const MappingType& mapping);

  // Build the mapping on a worker thread while the UI is idle so the next
  // updateMapping() call with the same mapping can validate and reuse it.
  void prebuildMapping(const MappingType& mapping);

  void updateParams(MOBase::log::Levels logLevel, env::CoreDumpTypes coreDumpType,
                    const QString& crashDumpsPath, std::chrono::seconds spawnDelay,
                    QString executableBlacklist, const QStringList& skipFileSuffixes,
                    const QStringList& skipDirectories);

  void updateForcedLibraries(
      const QList<MOBase::ExecutableForcedLoadSetting>& forcedLibraries);

private:
  void joinPrebuild();
  void updateMappingImpl(const MappingType& mapping, bool prebuild);

  LogWorker m_LogWorker;
  QThread m_WorkerThread;
  std::mutex m_UpdateMutex;
  std::thread m_PrebuildThread;
  std::atomic<bool> m_PrebuildRunning{false};
  bool m_HasMappingCache = false;
  MappingType m_CachedMapping;
  unsigned long long m_CacheGeneration = 0;
  unsigned long long m_CacheSigLo = 0;
  unsigned long long m_CacheSigHi = 0;
};

CrashDumpsType crashDumpsType(int type);

std::vector<HANDLE> getRunningUSVFSProcesses();

#endif  // USVFSCONNECTOR_H
