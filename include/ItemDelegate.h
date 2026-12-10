#pragma once

#include <QCache>
#include <QFont>
#include <QPixmap>
#include <QStringList>
#include <QStyledItemDelegate>

class QAbstractItemView;

// Paints one history entry as a card: number badge (1-9), then either the
// text wrapped over up to three lines or a thumbnail of the image, an info
// line below it (age, image size), and pin / delete buttons on the right.
// Cards are as tall as their content.
class ItemDelegate : public QStyledItemDelegate
{
    Q_OBJECT

public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;

    // The part of an item's visual rect a card is laid out in: the list's
    // width minus the scroll bar, whether or not the scroll bar shows. So
    // cards keep their size when it appears (measured against the visible
    // width, they would change height without the list laying them out
    // again). Clicks must be mapped through this too.
    static QRect layoutRect(const QAbstractItemView *view, const QRect &itemRect);
    // Hit areas inside a layoutRect(), used by the popup for clicks.
    static QRect pinButtonRect(const QRect &itemRect);
    static QRect deleteButtonRect(const QRect &itemRect);

    // Forgets the wrapped text and scaled thumbnails kept for painting; the
    // popup calls it whenever the history changes.
    void clearCache();

    static constexpr int PreviewLines = 3;
    // Thumbnails are scaled down to fit this height (logical pixels).
    static constexpr int ImageMaxHeight = 120;

private:
    struct Preview
    {
        QStringList lines;      // at most PreviewLines, each fits its width
        bool truncated = false; // more text follows the last line
    };
    struct CachedPreview
    {
        QFont font;
        QSize widths; // width beside the buttons, full width
        Preview preview;
    };
    struct CachedThumbnail
    {
        QSize size;
        qreal ratio = 1; // device pixel ratio it was scaled for
        QPixmap pixmap;  // null if the thumbnail can't be read
        bool transparent = false;
    };

    Preview preview(const QModelIndex &index, const QFont &font, const QRect &itemRect) const;
    CachedThumbnail thumbnail(const QModelIndex &index, const QSize &size, qreal ratio) const;
    int contentHeight(const QModelIndex &index, const QFont &font, const QRect &itemRect) const;

    // Wrapping text and smooth-scaling images is too slow to redo on every
    // repaint (hover, scrolling). Keyed by item id; an item never changes.
    mutable QCache<qint64, CachedPreview> m_previews{500};
    mutable QCache<qint64, CachedThumbnail> m_thumbnails{16 * 1024}; // KiB
};
