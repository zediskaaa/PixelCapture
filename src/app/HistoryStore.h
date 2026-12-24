#pragma once

#include "MediaTools.h"

#include <QDateTime>
#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>
#include <QThread>
#include <QVector>

struct HistoryItem {
    QString path;
    QDateTime date;
    QSize size;
    double fps = 0;
    double duration = 0;
    qint64 bytes = 0;
    QString codec;
    QImage thumbnail;  // filled in by the background scan
};

// Recording history: a small JSON file with metadata plus cached thumbnails. Files are inspected
// on a worker thread; entries whose file is gone disappear.
class HistoryStore : public QObject {
    Q_OBJECT
public:
    explicit HistoryStore(QObject* parent = nullptr);
    ~HistoryStore() override;

    const QVector<HistoryItem>& items() const { return items_; }  // newest first
    // Reads the output folder and the list again.
    void refresh(const QString& folder);
    void add(const QString& path);
    // Lists a recording that was just made at once; its thumbnail follows.
    void addFinished(const QString& path, const pc::MediaInfo& info);
    bool rename(const QString& path, const QString& newBaseName, QString* error);
    bool moveToTrash(const QString& path, QString* error);
    // Frees the decoded thumbnails while the page is not visible.
    void releaseThumbnails();

Q_SIGNALS:
    void changed();

private:
    void load();
    void save() const;
    void scan(const QStringList& paths);
    static QString thumbnailFile(const HistoryItem& item);

    QVector<HistoryItem> items_;
    QThread* worker_ = nullptr;
    QStringList queued_;
};
