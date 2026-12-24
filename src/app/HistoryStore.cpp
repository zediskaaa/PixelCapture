#include "HistoryStore.h"

#include "AppSettings.h"
#include "MediaTools.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>

namespace {

QString listFile() { return AppSettings::dataDir() + QStringLiteral("/history.json"); }
QString cleanPath(const QString& p) { return QDir::cleanPath(QDir::fromNativeSeparators(p)); }

bool newer(const HistoryItem& a, const HistoryItem& b) { return a.date > b.date; }

}  // namespace

HistoryStore::HistoryStore(QObject* parent) : QObject(parent) { load(); }

HistoryStore::~HistoryStore() {
    queued_.clear();
    if (worker_) {
        worker_->requestInterruption();
        worker_->wait();
    }
}

QString HistoryStore::thumbnailFile(const HistoryItem& item) {
    const auto key = (item.path + QString::number(item.bytes)).toUtf8();
    return AppSettings::dataDir() + QStringLiteral("/thumbnails/") +
           QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex().left(20)) + QStringLiteral(".jpg");
}

void HistoryStore::load() {
    QFile f(listFile());
    if (!f.open(QIODevice::ReadOnly)) return;
    for (const auto& v : QJsonDocument::fromJson(f.readAll()).array()) {
        const auto o = v.toObject();
        HistoryItem i;
        i.path = o[QStringLiteral("path")].toString();
        i.date = QDateTime::fromString(o[QStringLiteral("date")].toString(), Qt::ISODate);
        i.size = {o[QStringLiteral("width")].toInt(), o[QStringLiteral("height")].toInt()};
        i.fps = o[QStringLiteral("fps")].toDouble();
        i.duration = o[QStringLiteral("duration")].toDouble();
        i.bytes = qint64(o[QStringLiteral("bytes")].toDouble());
        i.codec = o[QStringLiteral("codec")].toString();
        if (!i.path.isEmpty()) items_.push_back(i);
    }
}

void HistoryStore::save() const {
    QJsonArray list;
    for (const auto& i : items_) {
        QJsonObject o;
        o[QStringLiteral("path")] = i.path;
        o[QStringLiteral("date")] = i.date.toString(Qt::ISODate);
        o[QStringLiteral("width")] = i.size.width();
        o[QStringLiteral("height")] = i.size.height();
        o[QStringLiteral("fps")] = i.fps;
        o[QStringLiteral("duration")] = i.duration;
        o[QStringLiteral("bytes")] = double(i.bytes);
        o[QStringLiteral("codec")] = i.codec;
        list.append(o);
    }
    QDir().mkpath(AppSettings::dataDir());
    QSaveFile f(listFile());
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(list).toJson(QJsonDocument::Compact));
    f.commit();
}

void HistoryStore::refresh(const QString& folder) {
    const auto before = items_.size();
    items_.removeIf([](const HistoryItem& i) { return !QFileInfo::exists(i.path); });
    QStringList todo;
    for (const auto& i : items_)
        if (i.thumbnail.isNull()) todo << i.path;
    const auto files = QDir(folder).entryInfoList({QStringLiteral("*.mkv"), QStringLiteral("*.mp4"), QStringLiteral("*.mov")}, QDir::Files, QDir::Time);
    for (const auto& f : files) {
        const auto path = cleanPath(f.absoluteFilePath());
        if (std::none_of(items_.begin(), items_.end(), [&](auto& i) { return i.path.compare(path, Qt::CaseInsensitive) == 0; })) todo << path;
    }
    if (items_.size() != before) save();
    Q_EMIT changed();
    scan(todo);
}

void HistoryStore::add(const QString& path) { scan({cleanPath(path)}); }

void HistoryStore::addFinished(const QString& path, const pc::MediaInfo& info) {
    HistoryItem item;
    item.path = cleanPath(path);
    item.date = QFileInfo(item.path).lastModified();
    item.size = {info.size.width, info.size.height};
    item.fps = info.fps;
    item.duration = info.duration;
    item.bytes = qint64(info.fileBytes);
    item.codec = QString::fromStdString(info.videoCodec).toUpper();
    items_.removeIf([&](const HistoryItem& i) { return i.path.compare(item.path, Qt::CaseInsensitive) == 0; });
    items_.push_front(item);
    save();
    Q_EMIT changed();
    scan({item.path});
}

void HistoryStore::scan(const QStringList& paths) {
    for (const auto& p : paths)
        if (!queued_.contains(p)) queued_ << p;
    if (worker_ || queued_.isEmpty()) return;
    const auto batch = std::exchange(queued_, {});
    worker_ = QThread::create([this, batch] {
        for (const auto& path : batch) {
            if (QThread::currentThread()->isInterruptionRequested()) return;
            HistoryItem item;
            item.path = path;
            const QFileInfo file(path);
            item.date = file.lastModified();
            item.bytes = file.size();
            try {
                const auto info = pc::probeMedia(path.toStdWString());
                item.size = {info.size.width, info.size.height};
                item.fps = info.fps;
                item.duration = info.duration;
                item.codec = QString::fromStdString(info.videoCodec).toUpper();
                const auto cache = thumbnailFile(item);
                if (!item.thumbnail.load(cache)) {
                    const auto picture = pc::extractThumbnail(path.toStdWString(), 320);
                    item.thumbnail = QImage(picture.bgra.data(), picture.size.width, picture.size.height, picture.size.width * 4, QImage::Format_RGB32).copy();
                    QDir().mkpath(QFileInfo(cache).path());
                    item.thumbnail.save(cache, "JPG", 88);
                }
            } catch (const std::exception&) {
            }
            if (item.duration <= 0) continue;  // unreadable, or still being recorded
            QMetaObject::invokeMethod(this, [this, item] {
                const auto it = std::find_if(items_.begin(), items_.end(), [&](auto& i) { return i.path.compare(item.path, Qt::CaseInsensitive) == 0; });
                if (it == items_.end()) items_.push_back(item);
                else *it = item;
                std::stable_sort(items_.begin(), items_.end(), newer);
                Q_EMIT changed();
            }, Qt::QueuedConnection);
        }
    });
    connect(worker_, &QThread::finished, this, [this] {
        worker_->deleteLater();
        worker_ = nullptr;
        save();
        scan({});
    });
    worker_->start(QThread::LowPriority);
}

bool HistoryStore::rename(const QString& path, const QString& name, QString* error) {
    static const QString forbidden = QStringLiteral("<>:\"/\\|?*");
    const auto trimmed = name.trimmed();
    if (trimmed.isEmpty() || std::any_of(trimmed.begin(), trimmed.end(), [](QChar c) { return forbidden.contains(c) || c.unicode() < 32; })) {
        *error = tr("A file name cannot be empty or contain any of these characters: < > : \" / \\ | ? *");
        return false;
    }
    const QFileInfo file(path);
    const auto target = file.dir().filePath(trimmed + QLatin1Char('.') + file.suffix());
    if (target == path) return true;
    if (QFileInfo::exists(target) && target.compare(path, Qt::CaseInsensitive) != 0) {
        *error = tr("A file with this name already exists.");
        return false;
    }
    if (!QFile::rename(path, target)) {
        *error = tr("The file could not be renamed. Another program may be using it.");
        return false;
    }
    for (auto& i : items_)
        if (i.path == path) i.path = cleanPath(target);
    save();
    Q_EMIT changed();
    return true;
}

bool HistoryStore::moveToTrash(const QString& path, QString* error) {
    if (QFileInfo::exists(path) && !QFile::moveToTrash(path)) {
        *error = tr("The file could not be moved to the Recycle Bin. Another program may be using it.");
        return false;
    }
    for (const auto& i : items_)
        if (i.path == path) QFile::remove(thumbnailFile(i));
    items_.removeIf([&](const HistoryItem& i) { return i.path == path; });
    save();
    Q_EMIT changed();
    return true;
}

void HistoryStore::releaseThumbnails() {
    for (auto& i : items_) i.thumbnail = {};
}
