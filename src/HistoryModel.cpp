#include "HistoryModel.h"

#include <QSet>

HistoryModel::HistoryModel(HistoryStore *store, QObject *parent)
    : QAbstractListModel(parent)
    , m_store(store)
{
    // The store may not be open yet; the owner calls reload() once it is.
    connect(m_store, &HistoryStore::changed, this, &HistoryModel::reload);
}

int HistoryModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_items.size());
}

QVariant HistoryModel::data(const QModelIndex &index, int role) const
{
    const ClipItem *item = itemAt(index.row());
    if (!index.isValid() || !item)
        return {};

    const bool isImage = item->kind == ClipItem::Kind::Image;
    switch (role) {
    case Qt::DisplayRole:
        // What screen readers announce; an image has no text.
        if (isImage) {
            return QStringLiteral("Image %1 × %2")
                .arg(item->imageSize.width())
                .arg(item->imageSize.height());
        }
        return item->text;
    case TextRole:
        return item->text;
    case IdRole:
        return item->id;
    case PinnedRole:
        return item->pinned;
    case CreatedAtRole:
        return item->createdAt;
    case IsImageRole:
        return isImage;
    case ImageSizeRole:
        return item->imageSize;
    case ThumbnailRole:
        return isImage ? thumbnail(item->id) : QImage();
    default:
        return {};
    }
}

QHash<int, QByteArray> HistoryModel::roleNames() const
{
    return {
        {IdRole, "id"},
        {TextRole, "text"},
        {PinnedRole, "pinned"},
        {CreatedAtRole, "createdAt"},
        {IsImageRole, "isImage"},
        {ImageSizeRole, "imageSize"},
        {ThumbnailRole, "thumbnail"},
    };
}

const ClipItem *HistoryModel::itemAt(int row) const
{
    if (row < 0 || row >= m_items.size())
        return nullptr;
    return &m_items[row];
}

void HistoryModel::reload()
{
    beginResetModel();
    m_items = m_store->items();
    // A deleted screenshot must not stay in memory.
    QSet<qint64> ids;
    for (const ClipItem &item : std::as_const(m_items))
        ids.insert(item.id);
    const QList<qint64> cached = m_thumbnails.keys();
    for (const qint64 id : cached) {
        if (!ids.contains(id))
            m_thumbnails.remove(id);
    }
    endResetModel();
}

QImage HistoryModel::thumbnail(qint64 id) const
{
    if (const QImage *cached = m_thumbnails.object(id))
        return *cached;
    const QImage image = m_store->thumbnail(id);
    // A missing or broken thumbnail is cached too (as a null image), so a
    // card with no picture does not hit the database on every repaint.
    const qsizetype kib = qMax<qsizetype>(1, image.sizeInBytes() / 1024);
    m_thumbnails.insert(id, new QImage(image), kib);
    return image;
}
