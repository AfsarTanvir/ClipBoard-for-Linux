#pragma once

#include "HistoryStore.h"

#include <QAbstractListModel>
#include <QCache>
#include <QImage>

// Read-only list model over HistoryStore, in the same order the popup shows.
class HistoryModel : public QAbstractListModel
{
    Q_OBJECT

public:
    enum Role {
        IdRole = Qt::UserRole + 1,
        TextRole,
        PinnedRole,
        CreatedAtRole,
        IsImageRole,
        ImageSizeRole,  // QSize, full size of an image
        ThumbnailRole,  // QImage, loaded from the store when first painted
    };

    explicit HistoryModel(HistoryStore *store, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    // Returns nullptr when row is out of range.
    const ClipItem *itemAt(int row) const;

public slots:
    void reload();

private:
    QImage thumbnail(qint64 id) const;

    HistoryStore *m_store;
    QList<ClipItem> m_items;
    // Decoded thumbnails, in KiB. Only the visible cards need one, so the
    // limit is well above what the popup shows at once; the rest are read
    // again from the database when scrolled back into view. An item's
    // thumbnail never changes and ids are never reused, so entries stay
    // valid across reloads; reload() drops those of removed items.
    mutable QCache<qint64, QImage> m_thumbnails{16 * 1024};
};
