#pragma once

#include <QByteArray>
#include <QImage>
#include <QList>
#include <QObject>
#include <QSize>
#include <QString>
#include <QTimer>

struct ClipItem
{
    enum class Kind { Text, Image };

    qint64 id = 0;
    Kind kind = Kind::Text;
    QString text;     // empty for images
    QSize imageSize;  // full size of an image, in pixels; empty for text
    bool pinned = false;
    qint64 createdAt = 0; // ms since epoch; refreshed when the same item is copied again
};

// An image ready to be stored: checked against the limits, hashed, encoded
// and with its thumbnail. Made by HistoryStore::prepareImage().
struct PreparedImage
{
    QString hash;
    QSize size;
    QByteArray png;
    QByteArray thumbnail;

    bool isValid() const { return !png.isEmpty(); }
};

// Persistent clipboard history backed by SQLite.
//
// Items are kept newest first. Unpinned items are capped at maxUnpinned, and
// unpinned images (which take far more space) also at maxImages; pinned items
// are never removed automatically.
class HistoryStore : public QObject
{
    Q_OBJECT

public:
    static constexpr int DefaultMaxImages = 25;

    explicit HistoryStore(const QString &dbPath, int maxUnpinned = 100,
                          int maxImages = DefaultMaxImages, QObject *parent = nullptr);
    ~HistoryStore() override;

    bool open();

    // Every item, without image data (see imageData() and thumbnail()).
    QList<ClipItem> items() const;

    // Adds text to the top of the history. Copying text that already exists
    // moves it back to the top instead of storing a duplicate.
    void addText(const QString &text);

    // Decodes image data as copied (any format Qt reads; PNG is then stored
    // as is) and does the slow work for addImage(): decoding, hashing,
    // encoding and the thumbnail. Returns an invalid result for data that
    // isn't an image or is over the limits; the size is checked before
    // decoding, so a small file claiming a huge size costs nothing.
    // Thread-safe, so it can run off the GUI thread.
    static PreparedImage prepareImage(const QByteArray &data);
    // The same from an image; png may hold it already encoded as PNG.
    static PreparedImage prepareImage(const QImage &image, const QByteArray &png = {});

    // Adds an image to the top of the history; the same pixels copied again
    // move to the top. copiedAt (ms since epoch, 0 = now) is when it was
    // copied: preparing takes time, and the history must keep the order of
    // the copies. An image copied before the last clearUnpinned() is dropped.
    void addImage(const PreparedImage &image, qint64 copiedAt = 0);
    void addImage(const QImage &image, const QByteArray &png = {})
    {
        addImage(prepareImage(image, png));
    }

    // The full image as PNG, or empty if id is not an image.
    QByteArray imageData(qint64 id) const;
    // A small copy for the popup (at most ThumbnailMaxSize), or a null image.
    QImage thumbnail(qint64 id) const;

    void setPinned(qint64 id, bool pinned);
    void remove(qint64 id);
    void clearUnpinned();
    // Only the unpinned items of one kind (the popup's Text and Images filters).
    void clearUnpinned(ClipItem::Kind kind);

    void setMaxUnpinned(int maxUnpinned);
    int maxUnpinned() const { return m_maxUnpinned; }
    // 0 means images are not saved.
    void setMaxImages(int maxImages);
    int maxImages() const { return m_maxImages; }

    // Texts larger than this are ignored to keep the database small.
    static constexpr int MaxTextLength = 1'000'000;
    // Larger images are ignored: 50 megapixels is above 8K, and the PNG limit
    // keeps one copy from taking a big part of the disk.
    static constexpr qint64 MaxImagePixels = 50'000'000;
    static constexpr qsizetype MaxImageBytes = 32 * 1024 * 1024;
    // Twice the size the popup shows, so thumbnails stay sharp on HiDPI screens.
    static constexpr QSize ThumbnailMaxSize{720, 280};

signals:
    void changed();

private:
    bool exec(const QString &sql);
    bool migrate();
    void prune();
    void startBigDelete();
    void endBigDelete();
    void reclaimSpace(bool all = false);
    void reclaimStep();
    void endReclaim();
    void finishReclaim();
    int nextRetry();
    void rewrite();
    bool vacuum();
    qint64 keptPages() const;
    qint64 pragma(const QString &name) const; // -1 if it fails

    QString m_dbPath;
    QString m_connectionName;
    bool m_canReclaim = false; // the database has auto_vacuum = INCREMENTAL
    bool m_rewritePending = false; // the user deleted something: leave no pieces
    QTimer m_rewriteTimer;
    int m_retryMs = 0;
    QTimer m_reclaimTimer; // runs while there is space to give back
    int m_maxUnpinned;
    int m_maxImages;
    qint64 m_clearedAt = 0; // last clearUnpinned(), ms since epoch
};
