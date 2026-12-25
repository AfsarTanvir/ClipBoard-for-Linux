#include "ItemDelegate.h"

#include "HistoryModel.h"
#include "Theme.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCursor>
#include <QDateTime>
#include <QFontInfo>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QTextLayout>

namespace {

constexpr int CardMargin = 4;   // gap around each card
constexpr int CardPadding = 10; // inside a card
constexpr int CardRadius = 6;
constexpr int BadgeSize = 20;
constexpr int ButtonSize = 22;
constexpr int ButtonInset = 5;     // from the card's top and right edges
constexpr int InfoGap = 4;         // between the content and the info line
constexpr int ImageMinHeight = 36; // room for a tiny or very wide image
constexpr int ThumbnailRadius = 4;
constexpr int CheckerSquare = 6;   // behind transparent images
// Only the start of a text can show, so long copies (up to 1,000,000
// characters) are never laid out in full.
constexpr int PreviewSourceChars = 1000;
constexpr qreal SmallFontScale = 0.85;

QRect cardRect(const QRect &itemRect)
{
    return itemRect.adjusted(CardMargin, CardMargin, -CardMargin, -CardMargin);
}

// Where the text or image goes, right of the number badge. Every card
// reserves the badge column, so content lines up even from item 10 on, which
// has no number. Lines level with the pin and delete buttons stop short of
// them; lines below use the full width.
struct ContentArea
{
    QPoint topLeft;
    int besideButtons = 0; // width next to the buttons
    int full = 0;          // width below them
    int buttonsBottom = 0; // offset from topLeft where the buttons end
};

ContentArea contentArea(const QRect &itemRect)
{
    const QRect card = cardRect(itemRect);
    const QRect pin = ItemDelegate::pinButtonRect(itemRect);
    ContentArea area;
    area.topLeft = QPoint(card.left() + CardPadding + BadgeSize + CardPadding, card.top() + CardPadding);
    area.besideButtons = pin.left() - CardPadding / 2 - area.topLeft.x();
    area.full = card.right() + 1 - CardPadding - area.topLeft.x();
    area.buttonsBottom = pin.bottom() + 1 - area.topLeft.y();
    return area;
}

QFont scaledFont(const QFont &font, qreal factor)
{
    QFont scaled = font;
    if (font.pointSizeF() > 0)
        scaled.setPointSizeF(font.pointSizeF() * factor);
    else if (font.pixelSize() > 0)
        scaled.setPixelSize(qMax(1, qRound(font.pixelSize() * factor)));
    return scaled;
}

// The info line is no bigger than with the system font: a big text size is
// for the copied text, and the room is better used for more of it.
QFont infoFont(const QFont &font)
{
    const QFont info = scaledFont(font, SmallFontScale);
    const qreal size = QFontInfo(info).pointSizeF();
    const qreal largest = QFontInfo(QApplication::font()).pointSizeF() * SmallFontScale;
    return size > largest ? scaledFont(info, largest / size) : info;
}

// The badge keeps its size, so its digit stops growing with the font once a
// line of it is as tall as the badge.
QFont badgeFont(const QFont &font)
{
    QFont badge = scaledFont(font, SmallFontScale);
    badge.setBold(true);
    const int height = QFontMetrics(badge).height();
    return height > BadgeSize ? scaledFont(badge, qreal(BadgeSize) / height) : badge;
}

// The start of the text as shown: leading blank lines skipped (the first
// line's indentation kept), trailing white space dropped, tabs as spaces,
// and newlines as the line breaks QTextLayout understands.
QString previewSource(const QString &text)
{
    QString head = text.left(PreviewSourceChars);
    qsizetype start = 0;
    for (qsizetype i = 0; i < head.size() && head.at(i).isSpace(); ++i) {
        if (head.at(i) == QLatin1Char('\n'))
            start = i + 1;
    }
    head.remove(0, start);
    while (!head.isEmpty() && head.back().isSpace())
        head.chop(1);
    head.remove(QLatin1Char('\r'));
    head.replace(QLatin1Char('\t'), QStringLiteral("    "));
    head.replace(QLatin1Char('\n'), QChar::LineSeparator);
    return head;
}

// The size an image is shown at: scaled down to fit the width and
// ImageMaxHeight, never enlarged.
QSize thumbnailSize(const QSize &imageSize, int width)
{
    if (imageSize.isEmpty())
        return {qMin(width, ImageMinHeight * 2), ImageMinHeight};
    QSize size = imageSize;
    if (size.width() > width || size.height() > ItemDelegate::ImageMaxHeight)
        size = size.scaled(width, ItemDelegate::ImageMaxHeight, Qt::KeepAspectRatio);
    return size.expandedTo({1, 1});
}

QString timeAgo(qint64 createdAt)
{
    const QDateTime then = QDateTime::fromMSecsSinceEpoch(createdAt);
    const QDateTime now = QDateTime::currentDateTime();
    const qint64 seconds = then.secsTo(now);
    if (seconds < 60)
        return QStringLiteral("Just now");
    if (seconds < 3600)
        return QStringLiteral("%1 min ago").arg(seconds / 60);
    const qint64 days = then.date().daysTo(now.date());
    if (days == 0)
        return QStringLiteral("%1 h ago").arg(seconds / 3600);
    if (days == 1)
        return QStringLiteral("Yesterday");
    if (days < 7)
        return QStringLiteral("%1 days ago").arg(days);
    return QLocale().toString(then.date(), then.date().year() == now.date().year()
                                               ? QStringLiteral("d MMM")
                                               : QStringLiteral("d MMM yyyy"));
}

QBrush makeCheckerBrush(const Theme::Palette &palette)
{
    QImage tile(2 * CheckerSquare, 2 * CheckerSquare, QImage::Format_RGB32);
    tile.fill(palette.checkerDark);
    for (int y = 0; y < tile.height(); ++y) {
        for (int x = 0; x < tile.width(); ++x) {
            if ((x / CheckerSquare + y / CheckerSquare) % 2 == 0)
                tile.setPixelColor(x, y, palette.checkerLight);
        }
    }
    return QBrush(tile);
}

// One tile per palette, so switching the theme never rebuilds it.
const QBrush &checkerBrush()
{
    static const QBrush dark = makeCheckerBrush(Theme::dark());
    static const QBrush light = makeCheckerBrush(Theme::light());
    return Theme::isDark() ? dark : light;
}

void drawThumbnail(QPainter *p, const QRect &target, const QPixmap &pixmap, bool transparent)
{
    QPainterPath shape;
    shape.addRoundedRect(QRectF(target), ThumbnailRadius, ThumbnailRadius);

    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setClipPath(shape);
    if (pixmap.isNull()) {
        // Thumbnail missing or unreadable: a plain box of the right shape.
        p->fillRect(target, Theme::colors().badge);
    } else {
        if (transparent)
            p->fillRect(target, checkerBrush());
        // Already scaled to the exact size (and device pixel ratio).
        p->drawPixmap(target.topLeft(), pixmap);
    }
    p->setClipping(false);
    p->setPen(QPen(Theme::colors().border, 1));
    p->drawPath(shape);
    p->restore();
}

void drawPin(QPainter *p, const QRect &r, bool pinned, bool hovered)
{
    const QColor color = pinned ? Theme::colors().accent : (hovered ? Theme::colors().text : Theme::colors().textDim);
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap));

    const QPointF c = QRectF(r).center();
    // Head of the pin, a short body and the needle.
    const QRectF head(c.x() - 4, c.y() - 7, 8, 7);
    QPainterPath path;
    path.addRoundedRect(head, 2, 2);
    if (pinned)
        p->fillPath(path, color);
    p->drawPath(path);
    p->drawLine(QPointF(c.x() - 6, c.y()), QPointF(c.x() + 6, c.y()));
    p->drawLine(QPointF(c.x(), c.y()), QPointF(c.x(), c.y() + 7));
    p->restore();
}

void drawCross(QPainter *p, const QRect &r, bool hovered)
{
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(QPen(hovered ? Theme::colors().danger : Theme::colors().textDim, 1.6, Qt::SolidLine, Qt::RoundCap));
    const QPointF c = QRectF(r).center();
    p->drawLine(c + QPointF(-4.5, -4.5), c + QPointF(4.5, 4.5));
    p->drawLine(c + QPointF(-4.5, 4.5), c + QPointF(4.5, -4.5));
    p->restore();
}

} // namespace

QRect ItemDelegate::layoutRect(const QAbstractItemView *view, const QRect &itemRect)
{
    QRect rect = itemRect;
    if (view) {
        rect.setWidth(qMax(1, view->width() - 2 * view->frameWidth()
                                  - view->verticalScrollBar()->sizeHint().width()));
    }
    return rect;
}

QRect ItemDelegate::pinButtonRect(const QRect &itemRect)
{
    const QRect card = cardRect(itemRect);
    return {card.right() + 1 - ButtonInset - 2 * ButtonSize, card.top() + ButtonInset,
            ButtonSize, ButtonSize};
}

QRect ItemDelegate::deleteButtonRect(const QRect &itemRect)
{
    const QRect card = cardRect(itemRect);
    return {card.right() + 1 - ButtonInset - ButtonSize, card.top() + ButtonInset,
            ButtonSize, ButtonSize};
}

void ItemDelegate::clearCache()
{
    m_previews.clear();
    m_thumbnails.clear();
}

// Wraps the text at word boundaries (or anywhere, for long words such as
// links) like Windows does, instead of cutting every line at the edge.
ItemDelegate::Preview ItemDelegate::preview(const QModelIndex &index, const QFont &font,
                                            const QRect &itemRect) const
{
    const ContentArea area = contentArea(itemRect);
    const QSize widths(area.besideButtons, area.full);
    const qint64 id = index.data(HistoryModel::IdRole).toLongLong();
    if (const CachedPreview *cached = m_previews.object(id)) {
        if (cached->widths == widths && cached->font == font)
            return cached->preview;
    }

    const QString text = index.data(HistoryModel::TextRole).toString();
    const QString source = previewSource(text);
    const int lineSpacing = QFontMetrics(font).lineSpacing();
    const auto widthOf = [&](qsizetype line) {
        return line * lineSpacing < area.buttonsBottom ? area.besideButtons : area.full;
    };

    Preview result;
    QTextLayout layout(source, font);
    QTextOption textOption;
    textOption.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout.setTextOption(textOption);
    layout.beginLayout();
    for (;;) {
        QTextLine line = layout.createLine();
        if (!line.isValid())
            break;
        if (result.lines.size() == PreviewLines) {
            result.truncated = true;
            break;
        }
        line.setLineWidth(widthOf(result.lines.size()));
        QString lineText = source.mid(line.textStart(), line.textLength());
        lineText.remove(QChar::LineSeparator);
        while (!lineText.isEmpty() && lineText.back().isSpace())
            lineText.chop(1);
        result.lines.append(lineText);
    }
    layout.endLayout();
    if (text.size() > PreviewSourceChars)
        result.truncated = true;

    const QFontMetrics fm(font);
    for (qsizetype i = 0; i < result.lines.size(); ++i) {
        QString line = result.lines[i];
        if (result.truncated && i == result.lines.size() - 1)
            line += QStringLiteral(" …");
        result.lines[i] = fm.elidedText(line, Qt::ElideRight, widthOf(i));
    }

    m_previews.insert(id, new CachedPreview{font, widths, result});
    return result;
}

ItemDelegate::CachedThumbnail ItemDelegate::thumbnail(const QModelIndex &index, const QSize &size,
                                                      qreal ratio) const
{
    const qint64 id = index.data(HistoryModel::IdRole).toLongLong();
    if (const CachedThumbnail *cached = m_thumbnails.object(id)) {
        if (cached->size == size && cached->ratio == ratio)
            return *cached;
    }

    CachedThumbnail result;
    result.size = size;
    result.ratio = ratio;
    const QImage source = index.data(HistoryModel::ThumbnailRole).value<QImage>();
    if (!source.isNull()) {
        // Scaled once with Qt's smooth (area-averaging) scaler; letting the
        // painter shrink a 720-pixel thumbnail on every repaint would look
        // jagged and cost time on each hover and scroll.
        QPixmap pixmap = QPixmap::fromImage(source.scaled(size * ratio, Qt::IgnoreAspectRatio,
                                                          Qt::SmoothTransformation));
        pixmap.setDevicePixelRatio(ratio);
        result.pixmap = pixmap;
        result.transparent = source.hasAlphaChannel();
    }
    const qint64 kib = qMax<qint64>(1, qint64(result.pixmap.width()) * result.pixmap.height() * 4 / 1024);
    m_thumbnails.insert(id, new CachedThumbnail(result), kib);
    return result;
}

// Height of the text or image above the info line. Images stay beside the
// buttons, which must not cover them.
int ItemDelegate::contentHeight(const QModelIndex &index, const QFont &font,
                                const QRect &itemRect) const
{
    if (index.data(HistoryModel::IsImageRole).toBool()) {
        const QSize size = thumbnailSize(index.data(HistoryModel::ImageSizeRole).toSize(),
                                         contentArea(itemRect).besideButtons);
        return qMax(size.height(), ImageMinHeight);
    }
    const int lines = int(qMax<qsizetype>(1, preview(index, font, itemRect).lines.size()));
    return lines * QFontMetrics(font).lineSpacing();
}

QSize ItemDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    const QRect itemRect = layoutRect(qobject_cast<const QAbstractItemView *>(option.widget),
                                      QRect(0, 0, option.rect.width(), 1000));
    const QFontMetrics infoMetrics(infoFont(option.font));
    const int height = CardPadding + contentHeight(index, option.font, itemRect) + InfoGap
        + infoMetrics.height() + CardPadding;
    // Tall enough for the buttons and the badge, whatever the content.
    const int minimum = qMax(ButtonInset + ButtonSize + CardPadding / 2, BadgeSize + 2 * CardPadding);
    return {itemRect.width(), qMax(height, minimum) + 2 * CardMargin};
}

void ItemDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                         const QModelIndex &index) const
{
    const auto *view = qobject_cast<const QAbstractItemView *>(option.widget);
    const QRect itemRect = layoutRect(view, option.rect);
    const bool selected = option.state & QStyle::State_Selected;
    const bool hovered = option.state & QStyle::State_MouseOver;
    const bool pinned = index.data(HistoryModel::PinnedRole).toBool();
    const bool isImage = index.data(HistoryModel::IsImageRole).toBool();
    const QRect card = cardRect(itemRect);
    const ContentArea area = contentArea(itemRect);
    const int left = area.topLeft.x();
    const int top = area.topLeft.y();

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);

    // Card background, with an accent outline for the keyboard selection.
    QPainterPath cardPath;
    cardPath.addRoundedRect(QRectF(card).adjusted(0.5, 0.5, -0.5, -0.5), CardRadius, CardRadius);
    painter->fillPath(cardPath, selected ? Theme::colors().cardSelected
                                         : (hovered ? Theme::colors().cardHover : Theme::colors().card));
    if (selected) {
        painter->setPen(QPen(Theme::colors().accent, 1));
        painter->drawPath(cardPath);
    }

    // Number badge for the first nine items: matches the 1-9 / Ctrl+Alt+N keys.
    if (index.row() < 9) {
        const QRect badge(card.left() + CardPadding, card.top() + CardPadding, BadgeSize, BadgeSize);
        QPainterPath badgePath;
        badgePath.addRoundedRect(QRectF(badge), 4, 4);
        painter->fillPath(badgePath, Theme::colors().badge);
        painter->setFont(badgeFont(option.font));
        painter->setPen(Theme::colors().textDim);
        painter->drawText(badge, Qt::AlignCenter, QString::number(index.row() + 1));
    }

    // Buttons are only shown on hover/selection, except a pinned pin which always shows.
    const QRect pinRect = pinButtonRect(itemRect);
    const QRect deleteRect = deleteButtonRect(itemRect);
    QPoint cursor(-1, -1);
    if (hovered && view)
        cursor = view->viewport()->mapFromGlobal(QCursor::pos());
    if (hovered || selected || pinned)
        drawPin(painter, pinRect, pinned, pinRect.contains(cursor));
    if (hovered || selected)
        drawCross(painter, deleteRect, deleteRect.contains(cursor));

    // The text or the image, then the info line under it.
    QString info;
    int infoTop = 0;
    if (isImage) {
        const QSize imageSize = index.data(HistoryModel::ImageSizeRole).toSize();
        const QSize shown = thumbnailSize(imageSize, area.besideButtons);
        const int boxHeight = qMax(shown.height(), ImageMinHeight);
        const QRect target(QPoint(left, top + (boxHeight - shown.height()) / 2), shown);
        const qreal ratio = painter->device() ? painter->device()->devicePixelRatioF() : 1.0;
        const CachedThumbnail picture = thumbnail(index, shown, ratio);
        drawThumbnail(painter, target, picture.pixmap, picture.transparent);
        infoTop = top + boxHeight + InfoGap;
        info = imageSize.isEmpty()
            ? QStringLiteral("Image")
            : QStringLiteral("Image · %1 × %2").arg(imageSize.width()).arg(imageSize.height());
    } else {
        const Preview text = preview(index, option.font, itemRect);
        const QFontMetrics fm(option.font);
        painter->setFont(option.font);
        painter->setPen(Theme::colors().text);
        int y = top + fm.ascent();
        for (const QString &line : text.lines) {
            painter->drawText(left, y, line);
            y += fm.lineSpacing();
        }
        infoTop = top + int(qMax<qsizetype>(1, text.lines.size())) * fm.lineSpacing() + InfoGap;
        if (text.truncated) {
            const qsizetype length = index.data(HistoryModel::TextRole).toString().size();
            info = QStringLiteral("%1 characters").arg(QLocale().toString(qint64(length)));
        }
    }

    const QString age = timeAgo(index.data(HistoryModel::CreatedAtRole).toLongLong());
    info = info.isEmpty() ? age : info + QStringLiteral(" · ") + age;
    const QFont smallFont = infoFont(option.font);
    const QFontMetrics infoMetrics(smallFont);
    painter->setFont(smallFont);
    painter->setPen(Theme::colors().textDim);
    painter->drawText(left, infoTop + infoMetrics.ascent(),
                      infoMetrics.elidedText(info, Qt::ElideRight, area.full));

    painter->restore();
}
