#include "modinforegular.h"
#include <windows.h>
#include <algorithm>
#include <atomic>

#include "categories.h"
#include "messagedialog.h"
#include "moddatacontent.h"
#include "organizercore.h"
#include "plugincontainer.h"
#include "report.h"
#include "settings.h"
#include <iplugingame.h>
#include <log.h>

#include <QApplication>
#include <QDataStream>
#include <QDirIterator>
#include <QFile>
#include <QHash>
#include <QMutex>
#include <QSaveFile>
#include <QSettings>

#include <sstream>

using namespace MOBase;
using namespace MOShared;

namespace
{
// Arguably this should be a class static or we should be using FileString rather
// than QString for the names. Or both.
static bool ByName(const ModInfo::Ptr& LHS, const ModInfo::Ptr& RHS)
{
  return QString::compare(LHS->name(), RHS->name(), Qt::CaseInsensitive) < 0;
}
}  // namespace

namespace {

inline bool metaIsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
inline bool metaIsSpecial(char c) { return c == '\n' || c == '\r' || c == '"' || c == ';' || c == '=' || c == '\\'; }

bool metaReadLine(const QByteArray& data, qsizetype& dataPos, qsizetype& lineStart,
                  qsizetype& lineLen, qsizetype& equalsPos)
{
  const qsizetype dataLen = data.size();
  bool inQuotes = false;
  equalsPos = -1;
  lineStart = dataPos;
  while (lineStart < dataLen && metaIsSpace(data.at(lineStart))) {
    ++lineStart;
  }
  qsizetype i = lineStart;
  while (i < dataLen) {
    char ch = data.at(i);
    while (!metaIsSpecial(ch)) {
      if (++i == dataLen) {
        goto break_out;
      }
      ch = data.at(i);
    }
    ++i;
    if (ch == '=') {
      if (!inQuotes && equalsPos == -1) {
        equalsPos = i - 1;
      }
    } else if (ch == '\n' || ch == '\r') {
      if (i == lineStart + 1) {
        ++lineStart;
      } else if (!inQuotes) {
        --i;
        goto break_out;
      }
    } else if (ch == '\\') {
      if (i < dataLen) {
        const char c1 = data.at(i++);
        if (i < dataLen) {
          const char c2 = data.at(i);
          if ((c1 == '\n' && c2 == '\r') || (c1 == '\r' && c2 == '\n')) {
            ++i;
          }
        }
      }
    } else if (ch == '"') {
      inQuotes = !inQuotes;
    } else {
      if (i == lineStart + 1) {
        while (i < dataLen && ((ch = data.at(i)) != '\n' && ch != '\r')) {
          ++i;
        }
        while (i < dataLen && metaIsSpace(data.at(i))) {
          ++i;
        }
        lineStart = i;
      } else if (!inQuotes) {
        --i;
        goto break_out;
      }
    }
  }
break_out:
  dataPos = i;
  lineLen = i - lineStart;
  return lineLen > 0;
}

void metaUnescapeKey(const QByteArray& key, QString& result)
{
  const QString decoded = QString::fromUtf8(key);
  const qsizetype size = decoded.size();
  qsizetype i = 0;
  while (i < size) {
    const char16_t ch = decoded.at(i).unicode();
    if (ch == '\\') {
      result += QChar('/');
      ++i;
      continue;
    }
    if (ch != '%' || i == size - 1) {
      result += QChar(ch);
      ++i;
      continue;
    }
    int numDigits = 2;
    qsizetype firstDigit = i + 1;
    if (decoded.at(i + 1).unicode() == 'U') {
      ++firstDigit;
      numDigits = 4;
    }
    if (firstDigit + numDigits > size) {
      result += QChar('%');
      ++i;
      continue;
    }
    bool ok = false;
    const char16_t value =
        QStringView(decoded).sliced(firstDigit, numDigits).toUShort(&ok, 16);
    if (!ok) {
      result += QChar('%');
      ++i;
      continue;
    }
    result += QChar(value);
    i = firstDigit + numDigits;
  }
}

inline int metaHexDigit(char c)
{
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

inline int metaOctDigit(char c)
{
  if (c >= '0' && c <= '7') return c - '0';
  return -1;
}

bool metaUnescapeValue(const QByteArray& bytes, QString& out)
{
  const char* str = bytes.constData();
  const qsizetype size = bytes.size();
  qsizetype i = 0;
  bool inQuotes = false;
  bool currentQuoted = false;
  while (i < size && (str[i] == ' ' || str[i] == '\t')) {
    ++i;
  }
  while (i < size) {
    const char ch = str[i];
    if (ch == '\\') {
      ++i;
      if (i >= size) {
        break;
      }
      const char e = str[i++];
      switch (e) {
      case 'a': out += QChar('\a'); break;
      case 'b': out += QChar('\b'); break;
      case 'f': out += QChar('\f'); break;
      case 'n': out += QChar('\n'); break;
      case 'r': out += QChar('\r'); break;
      case 't': out += QChar('\t'); break;
      case 'v': out += QChar('\v'); break;
      case '"': out += QChar('"'); break;
      case '?': out += QChar('?'); break;
      case '\'': out += QChar('\''); break;
      case '\\': out += QChar('\\'); break;
      case 'x': {
        char16_t value = 0;
        bool any = false;
        while (i < size) {
          const int h = metaHexDigit(str[i]);
          if (h < 0) break;
          value = char16_t((value << 4) | h);
          ++i;
          any = true;
        }
        if (any) {
          out += QChar(value);
        }
        break;
      }
      default: {
        const int o = metaOctDigit(e);
        if (o >= 0) {
          char16_t value = char16_t(o);
          while (i < size) {
            const int d = metaOctDigit(str[i]);
            if (d < 0) break;
            value = char16_t((value << 3) | d);
            ++i;
          }
          out += QChar(value);
        } else if (e == '\n' || e == '\r') {
          if (i < size && (str[i] == '\n' || str[i] == '\r') && str[i] != e) {
            ++i;
          }
        }
        break;
      }
      }
      continue;
    }
    if (ch == '"') {
      ++i;
      currentQuoted = true;
      inQuotes = !inQuotes;
      if (!inQuotes) {
        while (i < size && (str[i] == ' ' || str[i] == '\t')) ++i;
      }
      continue;
    }
    if (ch == ',') {
      if (!inQuotes) {
        return false;
      }
      out += QChar(',');
      ++i;
      continue;
    }
    qsizetype j = i + 1;
    while (j < size) {
      const char c = str[j];
      if (c == '\\' || c == '"' || c == ',') break;
      ++j;
    }
    out += QString::fromUtf8(str + i, static_cast<int>(j - i));
    i = j;
  }
  if (!currentQuoted) {
    while (!out.isEmpty() && (out.back() == u' ' || out.back() == u'\t')) {
      out.chop(1);
    }
  }
  return true;
}

const QString& metaInvalidColorVariant()
{
  static const QString value = []() {
    QString v = QStringLiteral("@Variant(");
    v += QChar(0);
    v += QChar(0);
    v += QChar(0);
    v += QChar(0x43);
    v += QChar(0);
    v += QChar(0xff);
    v += QChar(0xff);
    for (int i = 0; i < 8; ++i) v += QChar(0);
    v += QChar(')');
    return v;
  }();
  return value;
}

QString metaCanonicalRootKey(const QString& key)
{
  static const char* const known[] = {
      "comments", "notes", "gameName", "modid", "version", "newestVersion",
      "ignoredVersion", "installationFile", "nexusDescription", "nexusFileStatus",
      "nexusCategory", "repository", "converted", "validated", "url",
      "hasCustomURL", "lastNexusQuery", "lastNexusUpdate", "nexusLastModified",
      "color", "tracked", "endorsed", "category"};
  for (const char* k : known) {
    if (key.compare(QLatin1String(k), Qt::CaseInsensitive) == 0) {
      return QString::fromLatin1(k);
    }
  }
  return {};
}

// M-01: Rust meta.ini key/value extraction (mo2core_meta_parse_kv).
// C++ path is kept verbatim as the reference/fallback; MO2_META_RUST=0 forces
// C++, MO2_META_RUST=compare runs both and logs any mismatch.
struct MetaRustApi {
  using ParseKvFn = unsigned char* (*)(const unsigned char*, std::size_t, std::size_t*);
  using FreeBufferFn = void (*)(unsigned char*, std::size_t);
  ParseKvFn parseKv = nullptr;
  FreeBufferFn freeBuffer = nullptr;
  HMODULE module = nullptr;

  MetaRustApi()
  {
    wchar_t exePath[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
      log::warn("meta.ini Rust path: cannot resolve exe path");
      return;
    }
    std::wstring dllPath(exePath);
    const auto slash = dllPath.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    dllPath.resize(slash + 1);
    dllPath += L"mo2core.dll";
    module = LoadLibraryW(dllPath.c_str());
    if (module == nullptr) {
      log::warn("meta.ini Rust path: LoadLibraryW failed");
      return;
    }
    parseKv = reinterpret_cast<ParseKvFn>(GetProcAddress(module, "mo2core_meta_parse_kv"));
    freeBuffer = reinterpret_cast<FreeBufferFn>(GetProcAddress(module, "mo2core_free_buffer"));
    if (parseKv == nullptr || freeBuffer == nullptr) {
      log::warn("meta.ini Rust path: missing ABI exports (parseKv={} freeBuffer={})",
                parseKv != nullptr, freeBuffer != nullptr);
      FreeLibrary(module);
      module = nullptr;
      parseKv = nullptr;
      freeBuffer = nullptr;
    } else {
      log::info("meta.ini Rust path: loaded mo2core_meta_parse_kv");
    }
  }
  ~MetaRustApi()
  {
    if (module != nullptr) FreeLibrary(module);
  }
  bool available() const { return parseKv != nullptr && freeBuffer != nullptr; }
};

MetaRustApi& metaRustApi()
{
  static MetaRustApi api;
  return api;
}

int metaRustMode()
{
  static const int mode = []() {
    const QByteArray v = qgetenv("MO2_META_RUST");
    int m = 1;
    if (v == "0") m = 0;
    else if (v == "compare") m = 2;
    log::info("meta.ini Rust path mode={} (0=cpp,1=rust,2=compare)", m);
    return m;
  }();
  return mode;
}

std::atomic<int> g_metaRustMismatches{ 0 };

bool parseMetaIniKvCpp(const QByteArray& data, QHash<QString, QString>& vals)
{
  QString section;
  qsizetype dataPos = 0;
  for (;;) {
    qsizetype lineStart = 0, lineLen = 0, equalsPos = -1;
    if (!metaReadLine(data, dataPos, lineStart, lineLen, equalsPos)) {
      break;
    }
    const QByteArray line = data.mid(lineStart, lineLen);
    if (equalsPos >= 0) {
      equalsPos -= lineStart;
    }
    if (line.startsWith('[')) {
      const qsizetype close = line.indexOf(']');
      if (close < 0) {
        return false;
      }
      const QByteArray rawSec = line.mid(1, close - 1).trimmed();
      if (rawSec.compare("general", Qt::CaseInsensitive) == 0) {
        section.clear();
      } else {
        QString sec;
        metaUnescapeKey(rawSec, sec);
        if (sec.compare("installedFiles", Qt::CaseInsensitive) == 0) {
          section = QStringLiteral("installedFiles/");
        } else if (sec.compare("Plugins", Qt::CaseInsensitive) == 0) {
          section = QStringLiteral("Plugins/");
        } else {
          section = QStringLiteral("<other>/");
        }
      }
      continue;
    }
    if (equalsPos < 0) {
      continue;
    }
    const QByteArray rawKey = line.left(equalsPos).trimmed();
    QString key;
    metaUnescapeKey(rawKey, key);
    QString fullKey;
    if (section.isEmpty()) {
      fullKey = metaCanonicalRootKey(key);
      if (fullKey.isEmpty()) continue;
    } else if (section == QStringLiteral("installedFiles/")) {
      fullKey = section + key;
    } else if (section == QStringLiteral("Plugins/")) {
      fullKey = section + key;
    } else {
      continue;
    }
    QString value;
    if (!metaUnescapeValue(line.mid(equalsPos + 1), value)) {
      return false;
    }
    if (value.startsWith(u'@')) {
      if (!(fullKey == QStringLiteral("color") && value == metaInvalidColorVariant())) {
        return false;
      }
    }
    vals.insert(fullKey, value);
  }
  return true;
}

bool parseMetaIniKvRust(const QByteArray& data, QHash<QString, QString>& vals)
{
  auto& api = metaRustApi();
  if (!api.available()) {
    return false;
  }
  std::size_t len = 0;
  unsigned char* raw = api.parseKv(
      reinterpret_cast<const unsigned char*>(data.constData()),
      static_cast<std::size_t>(data.size()), &len);
  if (raw == nullptr) {
    return false;
  }
  struct BufferGuard {
    unsigned char* p;
    std::size_t n;
    ~BufferGuard()
    {
      if (p != nullptr && metaRustApi().freeBuffer != nullptr) {
        metaRustApi().freeBuffer(p, n);
      }
    }
  } guard{ raw, len };
  // Length-prefixed entries: [u32 LE key_len][key][u32 LE value_len][value]
  const unsigned char* p = raw;
  const unsigned char* end = raw + len;
  while (p < end) {
    const std::size_t remaining = static_cast<std::size_t>(end - p);
    if (remaining < 4) return false;
    const quint32 klen = static_cast<quint32>(p[0]) |
                         (static_cast<quint32>(p[1]) << 8) |
                         (static_cast<quint32>(p[2]) << 16) |
                         (static_cast<quint32>(p[3]) << 24);
    p += 4;
    if (static_cast<std::size_t>(end - p) < static_cast<std::size_t>(klen) + 4) return false;
    const QString key = QString::fromUtf8(reinterpret_cast<const char*>(p),
                                          static_cast<qsizetype>(klen));
    p += klen;
    const quint32 vlen = static_cast<quint32>(p[0]) |
                         (static_cast<quint32>(p[1]) << 8) |
                         (static_cast<quint32>(p[2]) << 16) |
                         (static_cast<quint32>(p[3]) << 24);
    p += 4;
    if (static_cast<std::size_t>(end - p) < static_cast<std::size_t>(vlen)) return false;
    const QString value = QString::fromUtf8(reinterpret_cast<const char*>(p),
                                            static_cast<qsizetype>(vlen));
    p += vlen;
    vals.insert(key, value);
  }
  return true;
}

bool parseMetaIniFast(const QByteArray& rawData, const QString& defaultGameName, ModInfoPreRead& pre)
{
  QByteArray data = rawData;
  if (data.startsWith("\xef\xbb\xbf")) {
    data.remove(0, 3);
  }
  QHash<QString, QString> vals;
  const int mode = metaRustMode();
  if (mode == 2) {
    QHash<QString, QString> cppVals;
    QHash<QString, QString> rustVals;
    const bool cppOk = parseMetaIniKvCpp(data, cppVals);
    const bool rustOk = parseMetaIniKvRust(data, rustVals);
    // Both paths rejecting the same file is agreement (C++ may have inserted
    // partial entries before returning false); compare maps only when both succeed.
    if (cppOk != rustOk || (cppOk && cppVals != rustVals)) {
      const int mismatchIndex = ++g_metaRustMismatches;
      log::error("meta.ini Rust/C++ mismatch #{}: cppOk={} rustOk={} cppKeys={} rustKeys={}",
                 mismatchIndex, cppOk, rustOk, cppVals.size(), rustVals.size());
    }
    if (!cppOk) return false;
    vals = std::move(cppVals);
  } else {
    bool ok = (mode != 1) ? false : parseMetaIniKvRust(data, vals);
    if (!ok) {
      vals.clear();
      ok = parseMetaIniKvCpp(data, vals);
      if (!ok) return false;
    }
  }

  auto get = [&](const char* key) -> const QString* {
    const auto it = vals.constFind(QString::fromLatin1(key));
    return it == vals.constEnd() ? nullptr : &it.value();
  };
  auto strOr = [&](const char* key, const QString& def) -> QString {
    const QString* v = get(key);
    return v ? *v : def;
  };
  auto intOr = [&](const char* key, int def) -> int {
    const QString* v = get(key);
    return v ? v->toInt() : def;
  };
  auto boolOr = [&](const char* key, bool def) -> bool {
    const QString* v = get(key);
    return v ? QVariant(*v).toBool() : def;
  };

  pre.comments           = strOr("comments", QString());
  pre.notes              = strOr("notes", QString());
  pre.gameName           = strOr("gameName", defaultGameName);
  pre.nexusID            = intOr("modid", -1);
  pre.version            = MOBase::VersionInfo(strOr("version", QString()));
  pre.newestVersion      = MOBase::VersionInfo(strOr("newestVersion", QString()));
  pre.ignoredVersion     = MOBase::VersionInfo(strOr("ignoredVersion", QString()));
  pre.installationFile   = strOr("installationFile", QString());
  pre.nexusDescription   = strOr("nexusDescription", QString());
  pre.nexusFileStatus    = intOr("nexusFileStatus", 1);
  pre.nexusCategory      = intOr("nexusCategory", 0);
  pre.repository         = strOr("repository", QStringLiteral("Nexus"));
  pre.converted          = boolOr("converted", false);
  pre.validated          = boolOr("validated", false);
  pre.customURL          = strOr("url", QString());
  pre.hasCustomURLPresent = vals.contains(QStringLiteral("hasCustomURL"));
  pre.hasCustomURL       = boolOr("hasCustomURL", false);
  pre.lastNexusQuery     = strOr("lastNexusQuery", QString());
  pre.lastNexusUpdate    = strOr("lastNexusUpdate", QString());
  if (const QString* nlm = get("nexusLastModified")) {
    pre.nexusLastModified = *nlm;
  } else {
    pre.nexusLastModified = QVariant(QDateTime::currentDateTimeUtc()).toString();
  }
  pre.color              = QColor();
  pre.tracked            = boolOr("tracked", false);
  pre.endorsedPresent    = vals.contains(QStringLiteral("endorsed"));
  if (pre.endorsedPresent) {
    pre.endorsed = QVariant(*get("endorsed"));
  }
  pre.categoriesString   = strOr("category", QString());

  const int numFiles = intOr("installedFiles/size", 0);
  pre.installedFiles.reserve(static_cast<std::size_t>(numFiles));
  for (int i = 1; i <= numFiles; ++i) {
    const QString baseKey = QStringLiteral("installedFiles/%1/").arg(i);
    const auto itMod = vals.constFind(baseKey + QStringLiteral("modid"));
    const auto itFile = vals.constFind(baseKey + QStringLiteral("fileid"));
    pre.installedFiles.emplace_back(itMod == vals.constEnd() ? 0 : itMod.value().toInt(),
                                    itFile == vals.constEnd() ? 0 : itFile.value().toInt());
  }

  for (auto it = vals.constBegin(); it != vals.constEnd(); ++it) {
    if (!it.key().startsWith(QStringLiteral("Plugins/"))) {
      continue;
    }
    const QString rest = it.key().mid(8);
    const qsizetype slash = rest.indexOf(u'/');
    if (slash <= 0) {
      continue;
    }
    if (rest.indexOf(u'/', slash + 1) >= 0) {
      return false;
    }
    const QString group = rest.left(slash);
    const QString keyName = rest.mid(slash + 1);
    if (keyName.isEmpty()) {
      continue;
    }
    pre.pluginSettings[group][keyName] = QVariant(it.value());
  }
  return true;
}

struct MetaCacheEntry {
  qint64 mtimeMs = 0;
  qint64 size = 0;
  qint64 dirMtimeMs = 0;
  bool archivesComputed = false;
  QStringList archives;
  QByteArray data;
};

QHash<QString, MetaCacheEntry> g_metaCache;
QHash<QString, MetaCacheEntry> g_metaCacheNew;
QMutex g_metaCacheMutex;
QString g_metaCacheDir;
constexpr quint32 kMetaCacheMagic = 0x4D4D4331;

bool metaLoadRaw(const QString& modPath, const QString& metaPath, qint64 dirMtimeMs,
                 QByteArray& out, bool& fromCache, qint64& mtimeMs, qint64& size,
                 QStringList& cachedArchives, bool& cachedArchivesComputed)
{
  const QFileInfo fi(metaPath);
  if (!fi.exists() || !fi.isFile()) {
    return false;
  }
  mtimeMs = fi.lastModified().toMSecsSinceEpoch();
  size = fi.size();
  const QString key = QDir::cleanPath(modPath);
  const auto it = g_metaCache.constFind(key);
  if (it != g_metaCache.constEnd() && it->mtimeMs == mtimeMs && it->size == size &&
      it->dirMtimeMs == dirMtimeMs) {
    out = it->data;
    if (it->archivesComputed) {
      cachedArchives = it->archives;
      cachedArchivesComputed = true;
    }
    fromCache = true;
    return true;
  }
  QFile file(metaPath);
  if (!file.open(QIODevice::ReadOnly)) {
    return false;
  }
  out = file.readAll();
  fromCache = false;
  return true;
}

void metaRememberRaw(const QString& modPath, QByteArray data, qint64 mtimeMs, qint64 size,
                     qint64 dirMtimeMs, bool archivesComputed, const QStringList& archives)
{
  MetaCacheEntry entry;
  entry.mtimeMs           = mtimeMs;
  entry.size              = size;
  entry.dirMtimeMs        = dirMtimeMs;
  entry.archivesComputed  = archivesComputed;
  entry.archives          = archives;
  entry.data              = std::move(data);
  QMutexLocker locker(&g_metaCacheMutex);
  g_metaCacheNew.insert(QDir::cleanPath(modPath), std::move(entry));
}

}  // namespace

namespace {
std::thread g_metaCacheLoadThread;
QString g_metaCacheLoadDir;
QMutex g_metaCacheLoadMutex;

void loadMetaIniCache(const QString& dataDirectory)
{
  g_metaCache.clear();
  {
    QMutexLocker locker(&g_metaCacheMutex);
    g_metaCacheNew.clear();
  }
  g_metaCacheDir = dataDirectory;
  QFile file(dataDirectory + QStringLiteral("/mod_meta_cache.dat"));
  if (!file.open(QIODevice::ReadOnly)) {
    return;
  }
  QDataStream stream(&file);
  stream.setVersion(QDataStream::Qt_6_0);
  quint32 magic = 0, version = 0, count = 0;
  stream >> magic >> version >> count;
  if (magic != kMetaCacheMagic || version != 2 || count > 20000) {
    return;
  }
  QHash<QString, MetaCacheEntry> loaded;
  loaded.reserve(static_cast<int>(count));
  for (quint32 i = 0; i < count; ++i) {
    QString key;
    qint64 mtimeMs = 0, size = 0, dirMtimeMs = 0;
    quint8 archivesComputed = 0;
    QStringList archives;
    QByteArray data;
    stream >> key >> mtimeMs >> size >> dirMtimeMs >> archivesComputed >> archives >> data;
    if (stream.status() != QDataStream::Ok) {
      return;
    }
    MetaCacheEntry entry;
    entry.mtimeMs           = mtimeMs;
    entry.size              = size;
    entry.dirMtimeMs        = dirMtimeMs;
    entry.archivesComputed  = archivesComputed != 0;
    entry.archives          = std::move(archives);
    entry.data              = std::move(data);
    loaded.insert(key, std::move(entry));
  }
  g_metaCache = std::move(loaded);
}

}  // namespace

void startMetaIniCacheLoad(const QString& dataDirectory)
{
  const QString cleaned = QDir::cleanPath(dataDirectory);
  std::thread toJoin;
  {
    QMutexLocker locker(&g_metaCacheLoadMutex);
    if (g_metaCacheLoadDir == cleaned)
      return;
    toJoin = std::move(g_metaCacheLoadThread);
    g_metaCacheLoadDir = cleaned;
  }
  if (toJoin.joinable())
    toJoin.join();
  {
    QMutexLocker locker(&g_metaCacheLoadMutex);
    g_metaCacheLoadThread = std::thread([dataDirectory]() { loadMetaIniCache(dataDirectory); });
  }
}

void waitMetaIniCacheLoad()
{
  std::thread toJoin;
  {
    QMutexLocker locker(&g_metaCacheLoadMutex);
    toJoin = std::move(g_metaCacheLoadThread);
    g_metaCacheLoadDir.clear();
  }
  if (toJoin.joinable())
    toJoin.join();
}

void ensureMetaIniCacheLoaded(const QString& dataDirectory)
{
  const QString cleaned = QDir::cleanPath(dataDirectory);
  bool started = false;
  {
    QMutexLocker locker(&g_metaCacheLoadMutex);
    started = (g_metaCacheLoadDir == cleaned && g_metaCacheLoadThread.joinable());
  }
  if (started) {
    waitMetaIniCacheLoad();
    return;
  }
  waitMetaIniCacheLoad();
  loadMetaIniCache(dataDirectory);
}

void saveMetaIniCache(const QString& dataDirectory)
{
  if (metaRustMode() == 2) {
    log::info("meta.ini Rust/C++ compare mismatches={}", g_metaRustMismatches.load());
  }
  QHash<QString, MetaCacheEntry> fresh;
  {
    QMutexLocker locker(&g_metaCacheMutex);
    fresh.swap(g_metaCacheNew);
  }
  if (fresh.isEmpty()) {
    return;
  }
  for (auto it = fresh.constBegin(); it != fresh.constEnd(); ++it) {
    g_metaCache.insert(it.key(), it.value());
  }
  QSaveFile file(dataDirectory + QStringLiteral("/mod_meta_cache.dat"));
  if (!file.open(QIODevice::WriteOnly)) {
    return;
  }
  QDataStream stream(&file);
  stream.setVersion(QDataStream::Qt_6_0);
  stream << kMetaCacheMagic << quint32(2) << quint32(g_metaCache.size());
  for (auto it = g_metaCache.constBegin(); it != g_metaCache.constEnd(); ++it) {
    stream << it.key() << it->mtimeMs << it->size << it->dirMtimeMs
           << quint8(it->archivesComputed ? 1 : 0) << it->archives << it->data;
  }
  file.commit();
}
ModInfoRegular::ModInfoRegular(const QDir& path, OrganizerCore& core)
    : ModInfoRegular(path, core,
                     preReadMeta(path.absolutePath(), core.managedGame()->gameShortName(),
                                 Settings::instance().archiveParsing()))
{}

ModInfoRegular::ModInfoRegular(const QDir& path, OrganizerCore& core,
                               const ModInfoPreRead& pre)
    : ModInfoWithConflictInfo(core), m_Name(path.dirName()),
      m_Path(path.absolutePath()), m_Repository(),
      m_GameName(core.managedGame()->gameShortName()), m_IsAlternate(false),
      m_Converted(false), m_Validated(false), m_MetaInfoChanged(false),
      m_EndorsedState(EndorsedState::ENDORSED_UNKNOWN),
      m_TrackedState(TrackedState::TRACKED_UNKNOWN),
      m_NexusBridge(&core.pluginContainer())
{
  m_CreationTime = pre.creationTime;
  // apply the snapshot pre-read in a worker thread (see ModInfo::updateFromDisc)
  applyPreReadMeta(pre);
  if (m_GameName.compare(core.managedGame()->gameShortName(), Qt::CaseInsensitive) != 0)
    if (!core.managedGame()->primarySources().contains(m_GameName, Qt::CaseInsensitive))
      m_IsAlternate = true;

  // populate m_Archives
  m_Archives = QStringList();
  if (Settings::instance().archiveParsing()) {
    if (pre.archivesComputed) {
      m_Archives = pre.archives;
    } else {
      archives(true);
    }
  }

  // pointer-to-member connects: the string-based SIGNAL()/SLOT() syntax parses
  // the signatures at runtime and is called for every mod (~3900 times), which
  // showed up in ModInfo::updateFromDisc()
  connect(&m_NexusBridge, &MOBase::IModRepositoryBridge::descriptionAvailable, this,
          &ModInfoRegular::nxmDescriptionAvailable);
  connect(&m_NexusBridge, &MOBase::IModRepositoryBridge::endorsementToggled, this,
          &ModInfoRegular::nxmEndorsementToggled);
  connect(&m_NexusBridge, &MOBase::IModRepositoryBridge::trackingToggled, this,
          &ModInfoRegular::nxmTrackingToggled);
  connect(&m_NexusBridge, &MOBase::IModRepositoryBridge::requestFailed, this,
          &ModInfoRegular::nxmRequestFailed);
}

ModInfoRegular::~ModInfoRegular()
{
  try {
    saveMeta();
  } catch (const std::exception& e) {
    log::error("failed to save meta information for \"{}\": {}", m_Name, e.what());
  }
}

bool ModInfoRegular::isEmpty() const
{
  QDirIterator iter(m_Path, QDir::NoDotAndDotDot | QDir::Files | QDir::Dirs);
  if (!iter.hasNext())
    return true;
  iter.next();
  if ((iter.fileName() == "meta.ini") && !iter.hasNext())
    return true;
  return false;
}

namespace {

void readMetaIniQSettings(const QString& modPath, const QString& defaultGameName,
                          ModInfoPreRead& pre)
{
  QSettings metaFile(modPath + "/meta.ini", QSettings::IniFormat);
  pre.comments           = metaFile.value("comments", "").toString();
  pre.notes              = metaFile.value("notes", "").toString();
  pre.gameName           = metaFile.value("gameName", defaultGameName).toString();
  pre.nexusID            = metaFile.value("modid", -1).toInt();
  const QString versionString = metaFile.value("version", "").toString();
  const QString newestVersion = metaFile.value("newestVersion", "").toString();
  const QString ignoredVersion = metaFile.value("ignoredVersion", "").toString();
  pre.version        = MOBase::VersionInfo(versionString);
  pre.newestVersion  = MOBase::VersionInfo(newestVersion);
  pre.ignoredVersion = MOBase::VersionInfo(ignoredVersion);
  pre.installationFile   = metaFile.value("installationFile", "").toString();
  pre.nexusDescription   = metaFile.value("nexusDescription", "").toString();
  pre.nexusFileStatus    = metaFile.value("nexusFileStatus", "1").toInt();
  pre.nexusCategory      = metaFile.value("nexusCategory", 0).toInt();
  pre.repository         = metaFile.value("repository", "Nexus").toString();
  pre.converted          = metaFile.value("converted", false).toBool();
  pre.validated          = metaFile.value("validated", false).toBool();
  pre.customURL          = metaFile.value("url").toString();
  pre.hasCustomURLPresent = metaFile.contains("hasCustomURL");
  pre.hasCustomURL       = metaFile.value("hasCustomURL").toBool();
  pre.lastNexusQuery     = metaFile.value("lastNexusQuery", "").toString();
  pre.lastNexusUpdate    = metaFile.value("lastNexusUpdate", "").toString();
  pre.nexusLastModified  = metaFile
                               .value("nexusLastModified", QDateTime::currentDateTimeUtc())
                               .toString();
  pre.color              = metaFile.value("color", QColor()).value<QColor>();
  pre.tracked            = metaFile.value("tracked", false).toBool();
  pre.endorsedPresent    = metaFile.contains("endorsed");
  if (pre.endorsedPresent) {
    pre.endorsed = metaFile.value("endorsed");
  }
  pre.categoriesString = metaFile.value("category", "").toString();

  int numFiles = metaFile.beginReadArray("installedFiles");
  pre.installedFiles.reserve(static_cast<std::size_t>(numFiles));
  for (int i = 0; i < numFiles; ++i) {
    metaFile.setArrayIndex(i);
    pre.installedFiles.emplace_back(metaFile.value("modid").toInt(),
                                    metaFile.value("fileid").toInt());
  }
  metaFile.endArray();

  metaFile.beginGroup("Plugins");
  for (auto pluginName : metaFile.childGroups()) {
    metaFile.beginGroup(pluginName);
    for (auto settingKey : metaFile.childKeys()) {
      pre.pluginSettings[pluginName][settingKey] = metaFile.value(settingKey);
    }
    metaFile.endGroup();
  }
  metaFile.endGroup();
}

}  // namespace

ModInfoPreRead ModInfoRegular::preReadMeta(const QString& modPath,
                                            const QString& defaultGameName,
                                            bool archiveParsing)
{
  ModInfoPreRead pre;
  const QFileInfo modDirInfo(modPath);
  pre.creationTime = modDirInfo.birthTime();
  const qint64 dirMtimeMs = modDirInfo.lastModified().toMSecsSinceEpoch();

  const QString metaPath = modPath + "/meta.ini";
  QByteArray raw;
  bool fromCache = false;
  qint64 mtimeMs = 0;
  qint64 size = 0;
  QStringList cachedArchives;
  bool cachedArchivesComputed = false;
  bool haveRaw = false;
  bool fastOk = false;
  if (metaLoadRaw(modPath, metaPath, dirMtimeMs, raw, fromCache, mtimeMs, size,
                  cachedArchives, cachedArchivesComputed)) {
    haveRaw = true;
    fastOk = parseMetaIniFast(raw, defaultGameName, pre);
    if (fastOk && fromCache && cachedArchivesComputed && archiveParsing) {
      pre.archives = cachedArchives;
      pre.archivesComputed = true;
    }
  } else if (!QFileInfo::exists(metaPath)) {
    pre.gameName          = defaultGameName;
    pre.repository        = QStringLiteral("Nexus");
    pre.nexusFileStatus   = 1;
    pre.nexusLastModified = QVariant(QDateTime::currentDateTimeUtc()).toString();
    fastOk                = true;
  }

  if (!fastOk) {
    readMetaIniQSettings(modPath, defaultGameName, pre);
  }

  if (archiveParsing && !pre.archivesComputed) {
    pre.archivesComputed = true;
    const QString base   = modPath + "/";
    {
      const std::wstring spec =
          QDir::toNativeSeparators(base + QStringLiteral("*")).toStdWString();
      WIN32_FIND_DATAW data;
      HANDLE h = ::FindFirstFileW(spec.c_str(), &data);
      if (h != INVALID_HANDLE_VALUE) {
        do {
          const QString name = QString::fromWCharArray(data.cFileName);
          if (name.endsWith(QStringLiteral(".bsa"), Qt::CaseInsensitive) ||
              name.endsWith(QStringLiteral(".ba2"), Qt::CaseInsensitive)) {
            pre.archives.append(base + name);
          }
        } while (::FindNextFileW(h, &data));
        ::FindClose(h);
      }
    }
    std::sort(pre.archives.begin(), pre.archives.end(),
              [](const QString& a, const QString& b) {
                return QString::compare(a, b, Qt::CaseInsensitive) < 0;
              });
  }
  if (haveRaw && fastOk &&
      (!fromCache || (pre.archivesComputed && !cachedArchivesComputed))) {
    metaRememberRaw(modPath, raw, mtimeMs, size, dirMtimeMs, pre.archivesComputed,
                    pre.archives);
  }
  return pre;
}

void ModInfoRegular::applyPreReadMeta(const ModInfoPreRead& pre)
{
  m_Comments         = pre.comments;
  m_Notes            = pre.notes;
  if (!pre.gameName.isEmpty()) {
    m_GameName = pre.gameName;
  }
  m_NexusID = pre.nexusID;
  m_Version          = pre.version;
  m_NewestVersion    = pre.newestVersion;
  m_IgnoredVersion   = pre.ignoredVersion;
  m_InstallationFile = pre.installationFile;
  m_NexusDescription = pre.nexusDescription;
  m_NexusFileStatus  = pre.nexusFileStatus;
  m_NexusCategory    = pre.nexusCategory;
  m_Repository       = pre.repository;
  m_Converted        = pre.converted;
  m_Validated        = pre.validated;

  m_CustomURL = pre.customURL;
  if (pre.hasCustomURLPresent) {
    m_HasCustomURL = pre.hasCustomURL;
  } else {
    if (m_NexusID > 0) {
      m_HasCustomURL = false;
    } else if (!m_CustomURL.isEmpty()) {
      m_HasCustomURL = true;
    }
  }

  m_LastNexusQuery   = QDateTime::fromString(pre.lastNexusQuery, Qt::ISODate);
  m_LastNexusUpdate  = QDateTime::fromString(pre.lastNexusUpdate, Qt::ISODate);
  m_NexusLastModified = QDateTime::fromString(pre.nexusLastModified, Qt::ISODate);
  m_NexusCategory    = pre.nexusCategory;
  m_Color            = pre.color;
  m_TrackedState     = pre.tracked ? TrackedState::TRACKED_TRUE
                                   : TrackedState::TRACKED_FALSE;

  if (pre.endorsedPresent) {
    if (pre.endorsed.canConvert<int>()) {
      using ut = std::underlying_type_t<EndorsedState>;
      switch (pre.endorsed.toInt()) {
      case static_cast<ut>(EndorsedState::ENDORSED_FALSE):
        m_EndorsedState = EndorsedState::ENDORSED_FALSE;
        break;
      case static_cast<ut>(EndorsedState::ENDORSED_TRUE):
        m_EndorsedState = EndorsedState::ENDORSED_TRUE;
        break;
      case static_cast<ut>(EndorsedState::ENDORSED_NEVER):
        m_EndorsedState = EndorsedState::ENDORSED_NEVER;
        break;
      default:
        m_EndorsedState = EndorsedState::ENDORSED_UNKNOWN;
        break;
      }
    } else {
      m_EndorsedState = pre.endorsed.toBool() ? EndorsedState::ENDORSED_TRUE
                                              : EndorsedState::ENDORSED_FALSE;
    }
  }

  QStringList categories = pre.categoriesString.split(',', Qt::SkipEmptyParts);
  for (QStringList::iterator iter = categories.begin(); iter != categories.end();
       ++iter) {
    bool ok        = false;
    int categoryID = iter->toInt(&ok);
    if (categoryID < 0) {
      continue;
    }
    if (ok && (categoryID != 0) &&
        (CategoryFactory::instance().categoryExists(categoryID))) {
      m_Categories.insert(categoryID);
      if (iter == categories.begin()) {
        m_PrimaryCategory = categoryID;
      }
    }
  }

  for (const auto& file : pre.installedFiles) {
    m_InstalledFileIDs.insert(file);
  }
  m_PluginSettings = pre.pluginSettings;
  m_MetaInfoChanged = false;
}

void ModInfoRegular::readMeta()
{
  applyPreReadMeta(preReadMeta(m_Path, m_GameName, false));
}void ModInfoRegular::saveMeta()
{
  // only write meta data if the mod directory exists
  if (m_MetaInfoChanged && QFile::exists(absolutePath())) {
    QSettings metaFile(absolutePath().append("/meta.ini"), QSettings::IniFormat);
    if (metaFile.status() == QSettings::NoError) {
      std::set<int> temp = m_Categories;
      temp.erase(m_PrimaryCategory);
      metaFile.setValue("category", QString("%1").arg(m_PrimaryCategory) + "," +
                                        SetJoin(temp, ","));
      metaFile.setValue("newestVersion", m_NewestVersion.canonicalString());
      metaFile.setValue("ignoredVersion", m_IgnoredVersion.canonicalString());
      metaFile.setValue("version", m_Version.canonicalString());
      metaFile.setValue("installationFile", m_InstallationFile);
      metaFile.setValue("repository", m_Repository);
      metaFile.setValue("gameName", m_GameName);
      metaFile.setValue("modid", m_NexusID);
      metaFile.setValue("comments", m_Comments);
      metaFile.setValue("notes", m_Notes);
      metaFile.setValue("nexusDescription", m_NexusDescription);
      metaFile.setValue("url", m_CustomURL);
      metaFile.setValue("hasCustomURL", m_HasCustomURL);
      metaFile.setValue("nexusFileStatus", m_NexusFileStatus);
      metaFile.setValue("lastNexusQuery", m_LastNexusQuery.toString(Qt::ISODate));
      metaFile.setValue("lastNexusUpdate", m_LastNexusUpdate.toString(Qt::ISODate));
      metaFile.setValue("nexusLastModified", m_NexusLastModified.toString(Qt::ISODate));
      metaFile.setValue("nexusCategory", m_NexusCategory);
      metaFile.setValue("converted", m_Converted);
      metaFile.setValue("validated", m_Validated);
      metaFile.setValue("color", m_Color);
      if (m_EndorsedState != EndorsedState::ENDORSED_UNKNOWN) {
        metaFile.setValue(
            "endorsed",
            static_cast<std::underlying_type_t<EndorsedState>>(m_EndorsedState));
      }
      if (m_TrackedState != TrackedState::TRACKED_UNKNOWN) {
        metaFile.setValue("tracked", static_cast<std::underlying_type_t<TrackedState>>(
                                         m_TrackedState));
      }

      metaFile.remove("installedFiles");
      metaFile.beginWriteArray("installedFiles");
      int idx = 0;
      for (auto iter = m_InstalledFileIDs.begin(); iter != m_InstalledFileIDs.end();
           ++iter) {
        metaFile.setArrayIndex(idx++);
        metaFile.setValue("modid", iter->first);
        metaFile.setValue("fileid", iter->second);
      }
      metaFile.endArray();

      // Plugin settings:
      metaFile.remove("Plugins");
      metaFile.beginGroup("Plugins");
      for (const auto& [pluginName, pluginSettings] : m_PluginSettings) {
        metaFile.beginGroup(pluginName);
        for (const auto& [settingName, settingValue] : pluginSettings) {
          metaFile.setValue(settingName, settingValue);
        }
        metaFile.endGroup();
      }
      metaFile.endGroup();

      metaFile.sync();  // sync needs to be called to ensure the file is created

      if (metaFile.status() == QSettings::NoError) {
        m_MetaInfoChanged = false;
      } else {
        log::error("failed to write {}/meta.ini: error {}", absolutePath(),
                   metaFile.status());
      }
    } else {
      log::error("failed to write {}/meta.ini: error {}", absolutePath(),
                 metaFile.status());
    }
  }
}

bool ModInfoRegular::updateAvailable() const
{
  if (m_IgnoredVersion.isValid() && (m_IgnoredVersion == m_NewestVersion)) {
    return false;
  }
  if (m_NexusFileStatus == 4 || m_NexusFileStatus == 6) {
    return true;
  }
  return m_NewestVersion.isValid() && (m_Version < m_NewestVersion);
}

bool ModInfoRegular::downgradeAvailable() const
{
  if (m_IgnoredVersion.isValid() && (m_IgnoredVersion == m_NewestVersion)) {
    return false;
  }
  return m_NewestVersion.isValid() && (m_NewestVersion < m_Version);
}

void ModInfoRegular::nxmDescriptionAvailable(QString, int, QVariant,
                                             QVariant resultData)
{
  QVariantMap result = resultData.toMap();
  setNexusDescription(result["description"].toString());

  if ((m_EndorsedState != EndorsedState::ENDORSED_NEVER) &&
      (result.contains("endorsement"))) {
    QVariantMap endorsement   = result["endorsement"].toMap();
    QString endorsementStatus = endorsement["endorse_status"].toString();
    if (endorsementStatus.compare("Endorsed", Qt::CaseInsensitive) == 00)
      setEndorsedState(EndorsedState::ENDORSED_TRUE);
    else if (endorsementStatus.compare("Abstained", Qt::CaseInsensitive) == 00)
      setEndorsedState(EndorsedState::ENDORSED_NEVER);
    else
      setEndorsedState(EndorsedState::ENDORSED_FALSE);
  }
  m_LastNexusQuery = QDateTime::currentDateTimeUtc();
  m_NexusLastModified =
      QDateTime::fromSecsSinceEpoch(result["updated_timestamp"].toInt(), Qt::UTC);
  m_MetaInfoChanged = true;
  saveMeta();
  disconnect(sender(), SIGNAL(descriptionAvailable(QString, int, QVariant, QVariant)));
  emit modDetailsUpdated(true);
}

void ModInfoRegular::nxmEndorsementToggled(QString, int, QVariant, QVariant resultData)
{
  QMap results = resultData.toMap();
  if (results["status"].toString().compare("Endorsed") == 0) {
    m_EndorsedState = EndorsedState::ENDORSED_TRUE;
  } else if (results["status"].toString().compare("Abstained") == 0) {
    m_EndorsedState = EndorsedState::ENDORSED_NEVER;
  } else {
    m_EndorsedState = EndorsedState::ENDORSED_FALSE;
  }
  m_MetaInfoChanged = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

void ModInfoRegular::nxmTrackingToggled(QString, int, QVariant, bool tracked)
{
  if (tracked)
    m_TrackedState = TrackedState::TRACKED_TRUE;
  else
    m_TrackedState = TrackedState::TRACKED_FALSE;
  m_MetaInfoChanged = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

void ModInfoRegular::nxmRequestFailed(QString, int, int, QVariant userData,
                                      int errorCode, const QString& errorMessage)
{
  QString fullMessage = errorMessage;
  if (userData.canConvert<int>() && (userData.toInt() == 1)) {
    fullMessage += "\nNexus will reject endorsements within 15 Minutes of a failed "
                   "attempt, the error message may be misleading.";
  }
  if (QApplication::activeWindow() != nullptr) {
    MessageDialog::showMessage(fullMessage, QApplication::activeWindow());
  }
  emit modDetailsUpdated(false);
}

bool ModInfoRegular::updateNXMInfo()
{
  if (needsDescriptionUpdate()) {
    m_NexusBridge.requestDescription(m_GameName, m_NexusID, QVariant());
    return true;
  }

  return false;
}

bool ModInfoRegular::needsDescriptionUpdate() const
{
  if (m_NexusID > 0) {
    QDateTime time   = QDateTime::currentDateTimeUtc();
    QDateTime target = m_LastNexusQuery.addDays(1);

    if (time >= target) {
      return true;
    }
  }

  return false;
}

void ModInfoRegular::setCategory(int categoryID, bool active)
{
  m_MetaInfoChanged = true;

  if (active) {
    m_Categories.insert(categoryID);
    if (m_PrimaryCategory == -1) {
      m_PrimaryCategory = categoryID;
    }
  } else {
    std::set<int>::iterator iter = m_Categories.find(categoryID);
    if (iter != m_Categories.end()) {
      m_Categories.erase(iter);
    }
    if (categoryID == m_PrimaryCategory) {
      if (m_Categories.size() == 0) {
        m_PrimaryCategory = -1;
      } else {
        m_PrimaryCategory = *(m_Categories.begin());
      }
    }
  }
}

bool ModInfoRegular::setName(const QString& name)
{
  if (name.contains('/') || name.contains('\\')) {
    return false;
  }

  QString newPath =
      m_Path.mid(0).replace(m_Path.length() - m_Name.length(), m_Name.length(), name);
  QDir modDir(m_Path.mid(0, m_Path.length() - m_Name.length()));

  if (m_Name.compare(name, Qt::CaseInsensitive) == 0) {
    QString tempName = name;
    tempName.append("_temp");
    while (modDir.exists(tempName)) {
      tempName.append("_");
    }
    if (!modDir.rename(m_Name, tempName)) {
      return false;
    }
    if (!modDir.rename(tempName, name)) {
      log::error(
          "rename to final name failed after successful rename to intermediate name");
      modDir.rename(tempName, m_Name);
      return false;
    }
  } else {
    if (!shellRename(modDir.absoluteFilePath(m_Name), modDir.absoluteFilePath(name))) {
      log::error("failed to rename mod {} (errorcode {})", name, ::GetLastError());
      return false;
    }
  }

  std::map<QString, unsigned int>::iterator nameIter = s_ModsByName.find(m_Name);
  if (nameIter != s_ModsByName.end()) {
    QMutexLocker locker(&s_Mutex);

    unsigned int index = nameIter->second;
    s_ModsByName.erase(nameIter);

    m_Name = name;
    m_Path = newPath;

    s_ModsByName[m_Name] = index;

    std::sort(s_Collection.begin(), s_Collection.end(), ModInfo::ByName);
    updateIndices();
  } else {  // otherwise mod isn't registered yet?
    m_Name = name;
    m_Path = newPath;
  }

  return true;
}

void ModInfoRegular::setComments(const QString& comments)
{
  m_Comments        = comments;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setNotes(const QString& notes)
{
  m_Notes           = notes;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setGameName(const QString& gameName)
{
  m_GameName        = gameName;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setNexusID(int modID)
{
  m_NexusID         = modID;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setVersion(const VersionInfo& version)
{
  m_Version         = version;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setNewestVersion(const VersionInfo& version)
{
  if (version != m_NewestVersion) {
    m_NewestVersion   = version;
    m_MetaInfoChanged = true;
  }
}

void ModInfoRegular::setNexusDescription(const QString& description)
{
  if (qHash(description) != qHash(m_NexusDescription)) {
    m_NexusDescription = description;
    m_MetaInfoChanged  = true;
  }
}

void ModInfoRegular::setEndorsedState(EndorsedState endorsedState)
{
  if (endorsedState != m_EndorsedState) {
    m_EndorsedState   = endorsedState;
    m_MetaInfoChanged = true;
  }
}

void ModInfoRegular::setTrackedState(TrackedState trackedState)
{
  if (trackedState != m_TrackedState) {
    m_TrackedState    = trackedState;
    m_MetaInfoChanged = true;
  }
}

void ModInfoRegular::setInstallationFile(const QString& fileName)
{
  m_InstallationFile = fileName;
  m_MetaInfoChanged  = true;
}

void ModInfoRegular::addNexusCategory(int categoryID)
{
  m_Categories.insert(CategoryFactory::instance().resolveNexusID(categoryID));
}

void ModInfoRegular::setIsEndorsed(bool endorsed)
{
  if (m_EndorsedState != EndorsedState::ENDORSED_NEVER) {
    m_EndorsedState =
        endorsed ? EndorsedState::ENDORSED_TRUE : EndorsedState::ENDORSED_FALSE;
    m_MetaInfoChanged = true;
  }
}

void ModInfoRegular::setNeverEndorse()
{
  m_EndorsedState   = EndorsedState::ENDORSED_NEVER;
  m_MetaInfoChanged = true;
}

void ModInfoRegular::setIsTracked(bool tracked)
{
  if (tracked != (m_TrackedState == TrackedState::TRACKED_TRUE)) {
    m_TrackedState = tracked ? TrackedState::TRACKED_TRUE : TrackedState::TRACKED_FALSE;
    m_MetaInfoChanged = true;
  }
}

void ModInfoRegular::setColor(QColor color)
{
  m_Color           = color;
  m_MetaInfoChanged = true;
}

QColor ModInfoRegular::color() const
{
  return m_Color;
}

void ModInfoRegular::endorse(bool doEndorse)
{
  if (doEndorse != (m_EndorsedState == EndorsedState::ENDORSED_TRUE)) {
    m_NexusBridge.requestToggleEndorsement(
        m_GameName, nexusId(), m_Version.canonicalString(), doEndorse, QVariant(1));
  }
}

void ModInfoRegular::track(bool doTrack)
{
  if (doTrack != (m_TrackedState == TrackedState::TRACKED_TRUE)) {
    m_NexusBridge.requestToggleTracking(m_GameName, nexusId(), doTrack, QVariant(1));
  }
}

void ModInfoRegular::markConverted(bool converted)
{
  m_Converted       = converted;
  m_MetaInfoChanged = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

void ModInfoRegular::markValidated(bool validated)
{
  m_Validated       = validated;
  m_MetaInfoChanged = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

QString ModInfoRegular::absolutePath() const
{
  return m_Path;
}

void ModInfoRegular::ignoreUpdate(bool ignore)
{
  if (ignore) {
    m_IgnoredVersion = m_NewestVersion;
  } else {
    m_IgnoredVersion.clear();
  }
  m_MetaInfoChanged = true;
}

bool ModInfoRegular::canBeUpdated() const
{
  QDateTime now    = QDateTime::currentDateTimeUtc();
  QDateTime target = getExpires();
  if (now >= target)
    return m_NexusID > 0;
  return false;
}

QDateTime ModInfoRegular::getExpires() const
{
  return m_LastNexusUpdate.addSecs(300);
}

std::vector<ModInfo::EFlag> ModInfoRegular::getFlags() const
{
  std::vector<ModInfo::EFlag> result = ModInfoWithConflictInfo::getFlags();
  if ((m_NexusID > 0) && (endorsedState() == EndorsedState::ENDORSED_FALSE) &&
      Settings::instance().nexus().endorsementIntegration()) {
    result.push_back(ModInfo::FLAG_NOTENDORSED);
  }
  if ((m_NexusID > 0) && (trackedState() == TrackedState::TRACKED_TRUE) &&
      Settings::instance().nexus().trackedIntegration()) {
    result.push_back(ModInfo::FLAG_TRACKED);
  }
  if (!isValid() && !m_Validated) {
    result.push_back(ModInfo::FLAG_INVALID);
  }
  if (m_Notes.length() != 0) {
    result.push_back(ModInfo::FLAG_NOTES);
  }
  if (m_PluginSelected) {
    result.push_back(ModInfo::FLAG_PLUGIN_SELECTED);
  }
  if (m_IsAlternate && !m_Converted) {
    result.push_back(ModInfo::FLAG_ALTERNATE_GAME);
  }
  return result;
}

std::set<int> ModInfoRegular::doGetContents() const
{
  auto contentFeature =
      m_Core.pluginContainer().gameFeatures().gameFeature<ModDataContent>();

  if (contentFeature) {
    auto result = contentFeature->getContentsFor(fileTree());
    return std::set<int>(std::begin(result), std::end(result));
  }

  return {};
}

int ModInfoRegular::getHighlight() const
{
  if (!isValid() && !m_Validated)
    return HIGHLIGHT_INVALID;
  auto flags = getFlags();
  if (std::find(flags.begin(), flags.end(), ModInfo::FLAG_PLUGIN_SELECTED) !=
      flags.end())
    return HIGHLIGHT_PLUGIN;
  return HIGHLIGHT_NONE;
}

QString ModInfoRegular::getDescription() const
{
  if (!isValid() && !m_Validated) {
    return tr("%1 contains no esp/esm/esl and no asset (textures, meshes, interface, "
              "...) directory")
        .arg(name());
  } else {
    const std::set<int>& categories = getCategories();
    std::wostringstream categoryString;
    categoryString << ToWString(tr("Categories: <br>"));
    CategoryFactory& categoryFactory = CategoryFactory::instance();
    for (std::set<int>::const_iterator catIter = categories.begin();
         catIter != categories.end(); ++catIter) {
      if (catIter != categories.begin()) {
        categoryString << " , ";
      }
      categoryString << "<span style=\"white-space: nowrap;\"><i>"
                     << ToWString(categoryFactory.getCategoryName(
                            categoryFactory.getCategoryIndex(*catIter)))
                     << "</font></span>";
    }

    return ToQString(categoryString.str());
  }
}

int ModInfoRegular::getNexusFileStatus() const
{
  return m_NexusFileStatus;
}

void ModInfoRegular::setNexusFileStatus(int status)
{
  m_NexusFileStatus = status;
  m_MetaInfoChanged = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

QString ModInfoRegular::comments() const
{
  return m_Comments;
}

QString ModInfoRegular::notes() const
{
  return m_Notes;
}

QDateTime ModInfoRegular::creationTime() const
{
  return m_CreationTime;
}

QString ModInfoRegular::getNexusDescription() const
{
  return m_NexusDescription;
}

QString ModInfoRegular::repository() const
{
  return m_Repository;
}

EndorsedState ModInfoRegular::endorsedState() const
{
  return m_EndorsedState;
}

TrackedState ModInfoRegular::trackedState() const
{
  return m_TrackedState;
}

QDateTime ModInfoRegular::getLastNexusUpdate() const
{
  return m_LastNexusUpdate;
}

void ModInfoRegular::setLastNexusUpdate(QDateTime time)
{
  m_LastNexusUpdate = time;
  m_MetaInfoChanged = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

QDateTime ModInfoRegular::getLastNexusQuery() const
{
  return m_LastNexusQuery;
}

void ModInfoRegular::setLastNexusQuery(QDateTime time)
{
  m_LastNexusQuery  = time;
  m_MetaInfoChanged = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

QDateTime ModInfoRegular::getNexusLastModified() const
{
  return m_NexusLastModified;
}

void ModInfoRegular::setNexusLastModified(QDateTime time)
{
  m_NexusLastModified = time;
  m_MetaInfoChanged   = true;
  saveMeta();
  emit modDetailsUpdated(true);
}

int ModInfoRegular::getNexusCategory() const
{
  return m_NexusCategory;
}

void ModInfoRegular::setNexusCategory(int category)
{
  m_NexusCategory   = category;
  m_MetaInfoChanged = true;
  saveMeta();
}

void ModInfoRegular::setCustomURL(QString const& url)
{
  m_CustomURL       = url;
  m_MetaInfoChanged = true;
}

QString ModInfoRegular::url() const
{
  return m_CustomURL;
}

void ModInfoRegular::setHasCustomURL(bool b)
{
  m_HasCustomURL    = b;
  m_MetaInfoChanged = true;
}

bool ModInfoRegular::hasCustomURL() const
{
  return m_HasCustomURL;
}

QStringList ModInfoRegular::archives(bool checkOnDisk)
{
  if (checkOnDisk) {
    // Win32 wildcard queries let the filesystem filter *.bsa / *.ba2 instead
    // of Qt enumerating every entry of all 700+ mod directories just to match
    // two suffixes (measured ~110 ms -> ~50 ms on 769 mods)
    QStringList result;
    const QString base = this->absolutePath() + "/";
    for (const wchar_t *pattern : {L"*.bsa", L"*.ba2"}) {
      const std::wstring spec =
          QDir::toNativeSeparators(base + QString::fromWCharArray(pattern)).toStdWString();
      WIN32_FIND_DATAW data;
      HANDLE h = ::FindFirstFileW(spec.c_str(), &data);
      if (h != INVALID_HANDLE_VALUE) {
        do {
          result.append(base + QString::fromWCharArray(data.cFileName));
        } while (::FindNextFileW(h, &data));
        ::FindClose(h);
      }
    }
    std::sort(result.begin(), result.end(), [](const QString &a, const QString &b) {
      return QString::compare(a, b, Qt::CaseInsensitive) < 0;
    });
    m_Archives = result;
  }
  return m_Archives;
}

void ModInfoRegular::addInstalledFile(int modId, int fileId)
{
  m_InstalledFileIDs.insert(std::make_pair(modId, fileId));
  m_MetaInfoChanged = true;
}

std::vector<QString> ModInfoRegular::getIniTweaks() const
{
  QString metaFileName = absolutePath().append("/meta.ini");
  QSettings metaFile(metaFileName, QSettings::IniFormat);

  std::vector<QString> result;

  int numTweaks = metaFile.beginReadArray("INI Tweaks");

  if (numTweaks != 0) {
    log::debug("{} active ini tweaks in {}", numTweaks,
               QDir::toNativeSeparators(metaFileName));
  }

  for (int i = 0; i < numTweaks; ++i) {
    metaFile.setArrayIndex(i);
    QString filename =
        absolutePath().append("/INI Tweaks/").append(metaFile.value("name").toString());
    result.push_back(filename);
  }
  metaFile.endArray();
  return result;
}

std::map<QString, QVariant>
ModInfoRegular::pluginSettings(const QString& pluginName) const
{
  auto itp = m_PluginSettings.find(pluginName);
  if (itp == std::end(m_PluginSettings)) {
    return {};
  }
  return itp->second;
}

QVariant ModInfoRegular::pluginSetting(const QString& pluginName, const QString& key,
                                       const QVariant& defaultValue) const
{
  auto itp = m_PluginSettings.find(pluginName);
  if (itp == std::end(m_PluginSettings)) {
    return defaultValue;
  }

  auto its = itp->second.find(key);
  if (its == std::end(itp->second)) {
    return defaultValue;
  }

  return its->second;
}

bool ModInfoRegular::setPluginSetting(const QString& pluginName, const QString& key,
                                      const QVariant& value)
{
  m_PluginSettings[pluginName][key] = value;
  m_MetaInfoChanged                 = true;
  saveMeta();
  return true;
}

std::map<QString, QVariant>
ModInfoRegular::clearPluginSettings(const QString& pluginName)
{
  auto itp = m_PluginSettings.find(pluginName);
  if (itp == std::end(m_PluginSettings)) {
    return {};
  }
  auto settings = itp->second;
  m_PluginSettings.erase(itp);
  saveMeta();
  return settings;
}
