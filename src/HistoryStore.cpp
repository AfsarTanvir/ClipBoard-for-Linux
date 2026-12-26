#include "HistoryStore.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QVariant>

#include <utility>

namespace {

// Schema versions, kept in PRAGMA user_version:
//   0  text only (0.1 and 0.2)
//   1  images: kind, width, height, image and thumbnail columns
constexpr int SchemaVersion = 1;

// Values of the kind column.
constexpr int KindText = 0;
constexpr int KindImage = 1;

constexpr char PngSignature[] = "\x89PNG\r\n\x1a\n";

// Free pages are given back to the disk once there are at least this many
// (4 MiB with SQLite's 4 KiB pages) and they are a quarter of the file.
constexpr qint64 ReclaimMinPages = 1024;
// How many go in one step, and the pause that lets the app work in between.
constexpr int ReclaimStepPages = 512;
constexpr int ReclaimPauseMs = 10;
// Another program is reading the database: try again later.
constexpr int ReclaimRetryMs = 2000;
constexpr int MaxRetryMs = 10 * 60 * 1000; // doubles up to this
// The file is rewritten once the user has stopped deleting, and only if that
// is quick: at most 4 MiB kept while the app runs, 32 MiB when it quits.
constexpr int RewriteDelayMs = 2000;
constexpr qint64 RewriteMaxPages = 1024;
constexpr qint64 QuitRewriteMaxPages = 8192;
// How long quitting frees pages: updates and the install scripts wait 8 to
// 15 s for the app to go. open() does the rest.
constexpr int ReclaimQuitMs = 3000;

// The history holds whatever was copied, so only the user may read it, also
// where the home folder is open to others. SQLite gives its -wal and -shm
// files the permissions of the database.
void makePrivate(const QString &dbPath)
{
    constexpr QFile::Permissions PrivateFile = QFile::ReadOwner | QFile::WriteOwner;
    const QString folder = QFileInfo(dbPath).absolutePath();
    if (!QFile::setPermissions(folder, PrivateFile | QFile::ExeOwner))
        qWarning("HistoryStore: cannot make %s private", qPrintable(folder));
    if (!QFileInfo::exists(dbPath)) {
        // Before SQLite makes it, readable by everyone.
        QFile file(dbPath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly, PrivateFile))
            qWarning("HistoryStore: cannot create %s", qPrintable(dbPath));
        return;
    }
    for (const char *suffix : {"", "-wal", "-shm"}) {
        const QString file = dbPath + QLatin1String(suffix);
        if (QFileInfo::exists(file) && !QFile::setPermissions(file, PrivateFile))
            qWarning("HistoryStore: cannot make %s private", qPrintable(file));
    }
}

bool isPng(const QByteArray &data)
{
    return data.startsWith(QByteArrayView(PngSignature, sizeof PngSignature - 1));
}

QString hashOf(const QString &text)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256).toHex());
}

// Hashes the pixels rather than the encoded file, so the same picture copied
// from two apps (which encode it differently) is still one item. The prefix
// keeps image hashes apart from text hashes in the shared UNIQUE column.
QString hashOf(const QImage &image)
{
    // RGB32 is ARGB32 with every alpha 0xff, so the usual formats (opaque
    // screenshots decode to RGB32) are hashed without a full-size copy.
    const bool argbLayout = image.format() == QImage::Format_RGB32
        || image.format() == QImage::Format_ARGB32;
    const QImage pixels = argbLayout ? image : image.convertToFormat(QImage::Format_ARGB32);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const qint32 size[] = {pixels.width(), pixels.height()};
    hash.addData(QByteArrayView(reinterpret_cast<const char *>(size), sizeof size));
    const qsizetype rowBytes = qsizetype(pixels.width()) * 4;
    for (int y = 0; y < pixels.height(); ++y)
        hash.addData(QByteArrayView(reinterpret_cast<const char *>(pixels.constScanLine(y)), rowBytes));
    return QStringLiteral("image:") + QString::fromLatin1(hash.result().toHex());
}

QByteArray encodePng(const QImage &image)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG"))
        return {};
    return bytes;
}

} // namespace

HistoryStore::HistoryStore(const QString &dbPath, int maxUnpinned, int maxImages, QObject *parent)
    : QObject(parent)
    , m_dbPath(dbPath)
    , m_connectionName(QStringLiteral("history-") + QUuid::createUuid().toString(QUuid::WithoutBraces))
    , m_maxUnpinned(qMax(1, maxUnpinned))
    , m_maxImages(qMax(0, maxImages))
{
    connect(&m_reclaimTimer, &QTimer::timeout, this, &HistoryStore::reclaimStep);
    m_rewriteTimer.setSingleShot(true);
    connect(&m_rewriteTimer, &QTimer::timeout, this, &HistoryStore::rewrite);
}

HistoryStore::~HistoryStore()
{
    // What was deleted must not stay in the file until the next start.
    if (m_reclaimTimer.isActive() || m_rewritePending)
        finishReclaim();
    {
        QSqlDatabase db = QSqlDatabase::database(m_connectionName, false);
        if (db.isOpen())
            db.close();
    }
    QSqlDatabase::removeDatabase(m_connectionName);
}

bool HistoryStore::open()
{
    QDir().mkpath(QFileInfo(m_dbPath).absolutePath());
    makePrivate(m_dbPath);

    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    db.setDatabaseName(m_dbPath);
    if (!db.open()) {
        qWarning("HistoryStore: cannot open %s: %s", qPrintable(m_dbPath),
                 qPrintable(db.lastError().text()));
        return false;
    }

    // auto_vacuum only takes effect on a new database, before its first
    // table; migrate() switches older databases over. INCREMENTAL, not FULL:
    // FULL would move megabytes of other images around on every commit that
    // deletes one; reclaimSpace() frees space only when there is a lot of it.
    // The WAL file is cut back to 4 MiB after checkpoints, so one large image
    // does not leave it big for as long as the app runs.
    const bool ok = exec(QStringLiteral("PRAGMA auto_vacuum = INCREMENTAL"))
        && exec(QStringLiteral("PRAGMA journal_mode=WAL"))
        && exec(QStringLiteral("PRAGMA journal_size_limit = 4194304"))
        && exec(QStringLiteral("PRAGMA secure_delete = ON")) // Ubuntu's default
        // VACUUM would copy the history to a file in /var/tmp. It runs only
        // for small ones (see QuitRewriteMaxPages) and in migrate().
        && exec(QStringLiteral("PRAGMA temp_store = MEMORY"))
        && exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS items ("
            "  id         INTEGER PRIMARY KEY AUTOINCREMENT,"
            "  content    TEXT    NOT NULL,"
            "  hash       TEXT    NOT NULL UNIQUE,"
            "  pinned     INTEGER NOT NULL DEFAULT 0,"
            "  created_at INTEGER NOT NULL"
            ")"))
        && exec(QStringLiteral(
            "CREATE INDEX IF NOT EXISTS items_created_at ON items(created_at DESC)"))
        && migrate();
    if (ok) {
        m_canReclaim = pragma(QStringLiteral("auto_vacuum")) == 2;
        // The app may have been killed half-way through giving space back. No
        // rewrite: it would slow down every quit although nothing was deleted.
        m_retryMs = ReclaimRetryMs;
        m_reclaimTimer.start(ReclaimPauseMs);
    }
    return ok;
}

bool HistoryStore::migrate()
{
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    int version = 0;
    {
        QSqlQuery query(db);
        if (!query.exec(QStringLiteral("PRAGMA user_version")) || !query.next()) {
            qWarning("HistoryStore: cannot read the schema version: %s",
                     qPrintable(query.lastError().text()));
            return false;
        }
        version = query.value(0).toInt();
    }
    // A newer version keeps the columns this one uses.
    if (version >= SchemaVersion)
        return true;

    // One transaction, so a failed upgrade leaves the database as it was.
    bool ok = db.transaction();
    if (ok && version < 1) {
        // Appended, so the large image columns come last and reading the
        // list, which skips them, never loads image data from disk. The
        // small thumbnail comes before the full image, so loading it does
        // not walk through the image's pages either.
        ok = exec(QStringLiteral("ALTER TABLE items ADD COLUMN kind INTEGER NOT NULL DEFAULT 0"))
            && exec(QStringLiteral("ALTER TABLE items ADD COLUMN width INTEGER NOT NULL DEFAULT 0"))
            && exec(QStringLiteral("ALTER TABLE items ADD COLUMN height INTEGER NOT NULL DEFAULT 0"))
            && exec(QStringLiteral("ALTER TABLE items ADD COLUMN thumbnail BLOB"))
            && exec(QStringLiteral("ALTER TABLE items ADD COLUMN image BLOB"));
    }
    ok = ok && exec(QStringLiteral("PRAGMA user_version = %1").arg(SchemaVersion)) && db.commit();
    if (!ok) {
        db.rollback();
        qWarning("HistoryStore: cannot upgrade %s to schema version %d", qPrintable(m_dbPath),
                 SchemaVersion);
        return false;
    }

    // Images take megabytes, and without auto_vacuum the file would keep its
    // largest size after they are removed. A database made before images were
    // supported can only be switched (to the mode open() asked for) by
    // rebuilding it with VACUUM, which is quick now, while it holds only text.
    // If that fails, it keeps working as before.
    if (version < 1) {
        QSqlQuery query(db);
        const bool off = query.exec(QStringLiteral("PRAGMA auto_vacuum")) && query.next()
            && query.value(0).toInt() == 0;
        query.finish();
        if (off)
            exec(QStringLiteral("VACUUM"));
    }
    return true;
}

QList<ClipItem> HistoryStore::items() const
{
    QList<ClipItem> result;
    QSqlQuery query(QSqlDatabase::database(m_connectionName));
    query.exec(QStringLiteral(
        "SELECT id, kind, content, pinned, created_at, width, height FROM items "
        "ORDER BY created_at DESC, id DESC"));
    while (query.next()) {
        ClipItem item;
        item.id = query.value(0).toLongLong();
        item.kind = query.value(1).toInt() == KindImage ? ClipItem::Kind::Image : ClipItem::Kind::Text;
        item.text = query.value(2).toString();
        item.pinned = query.value(3).toBool();
        item.createdAt = query.value(4).toLongLong();
        if (item.kind == ClipItem::Kind::Image)
            item.imageSize = QSize(query.value(5).toInt(), query.value(6).toInt());
        result.append(item);
    }
    return result;
}

void HistoryStore::addText(const QString &text)
{
    if (text.trimmed().isEmpty() || text.size() > MaxTextLength)
        return;

    QSqlQuery query(QSqlDatabase::database(m_connectionName));
    query.prepare(QStringLiteral(
        "INSERT INTO items (content, hash, pinned, created_at) VALUES (?, ?, 0, ?) "
        "ON CONFLICT(hash) DO UPDATE SET created_at = excluded.created_at"));
    query.addBindValue(text);
    query.addBindValue(hashOf(text));
    query.addBindValue(QDateTime::currentMSecsSinceEpoch());
    if (!query.exec()) {
        qWarning("HistoryStore: insert failed: %s", qPrintable(query.lastError().text()));
        return;
    }

    prune();
    emit changed();
}

PreparedImage HistoryStore::prepareImage(const QByteArray &data)
{
    // A PNG over the size limit would be refused after decoding anyway.
    if (isPng(data) && data.size() > MaxImageBytes)
        return {};

    QBuffer buffer;
    buffer.setData(data);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setDecideFormatFromContent(true);
    // Read from the header, before any pixels are decoded. (A format that
    // can't tell still stays under Qt's own allocation limit, and the pixel
    // limit is checked again below.)
    const QSize size = reader.size();
    if (size.isValid() && qint64(size.width()) * size.height() > MaxImagePixels)
        return {};

    QImage image;
    if (!reader.read(&image))
        return {};
    return prepareImage(image, isPng(data) ? data : QByteArray());
}

PreparedImage HistoryStore::prepareImage(const QImage &image, const QByteArray &png)
{
    if (image.isNull() || qint64(image.width()) * image.height() > MaxImagePixels)
        return {};

    PreparedImage prepared;
    prepared.png = isPng(png) ? png : encodePng(image);
    if (prepared.png.isEmpty() || prepared.png.size() > MaxImageBytes)
        return {};
    prepared.size = image.size();
    prepared.hash = hashOf(image);

    prepared.thumbnail = prepared.png;
    if (image.width() > ThumbnailMaxSize.width() || image.height() > ThumbnailMaxSize.height()) {
        // At least 1 pixel each way, or a long thin strip would scale to nothing.
        const QSize fitted = image.size().scaled(ThumbnailMaxSize, Qt::KeepAspectRatio).expandedTo({1, 1});
        prepared.thumbnail = encodePng(image.scaled(fitted, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
    }
    return prepared;
}

void HistoryStore::addImage(const PreparedImage &image, qint64 copiedAt)
{
    if (!image.isValid() || m_maxImages == 0)
        return;
    if (copiedAt == 0)
        copiedAt = QDateTime::currentMSecsSinceEpoch();
    else if (copiedAt <= m_clearedAt)
        return; // copied before Clear all, which the user expects to remove it

    // MAX keeps the newer time when two copies of the same picture finish
    // preparing in the opposite order.
    QSqlQuery query(QSqlDatabase::database(m_connectionName));
    query.prepare(QStringLiteral(
        "INSERT INTO items (content, hash, pinned, created_at, kind, width, height, thumbnail, image) "
        "VALUES ('', ?, 0, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(hash) DO UPDATE SET created_at = MAX(created_at, excluded.created_at)"));
    query.addBindValue(image.hash);
    query.addBindValue(copiedAt);
    query.addBindValue(KindImage);
    query.addBindValue(image.size.width());
    query.addBindValue(image.size.height());
    query.addBindValue(image.thumbnail);
    query.addBindValue(image.png);
    if (!query.exec()) {
        qWarning("HistoryStore: image insert failed: %s", qPrintable(query.lastError().text()));
        return;
    }

    prune();
    emit changed();
}

QByteArray HistoryStore::imageData(qint64 id) const
{
    QSqlQuery query(QSqlDatabase::database(m_connectionName));
    query.prepare(QStringLiteral("SELECT image FROM items WHERE id = ? AND kind = ?"));
    query.addBindValue(id);
    query.addBindValue(KindImage);
    if (query.exec() && query.next())
        return query.value(0).toByteArray();
    return {};
}

QImage HistoryStore::thumbnail(qint64 id) const
{
    QSqlQuery query(QSqlDatabase::database(m_connectionName));
    query.prepare(QStringLiteral("SELECT thumbnail FROM items WHERE id = ? AND kind = ?"));
    query.addBindValue(id);
    query.addBindValue(KindImage);
    if (query.exec() && query.next())
        return QImage::fromData(query.value(0).toByteArray(), "PNG");
    return {};
}

void HistoryStore::setPinned(qint64 id, bool pinned)
{
    QSqlQuery query(QSqlDatabase::database(m_connectionName));
    query.prepare(QStringLiteral("UPDATE items SET pinned = ? WHERE id = ?"));
    query.addBindValue(pinned ? 1 : 0);
    query.addBindValue(id);
    query.exec();

    // Unpinning can push the unpinned count over the limit.
    prune();
    emit changed();
}

void HistoryStore::remove(qint64 id)
{
    QSqlQuery query(QSqlDatabase::database(m_connectionName));
    query.prepare(QStringLiteral("DELETE FROM items WHERE id = ?"));
    query.addBindValue(id);
    query.exec();
    query.finish();
    reclaimSpace(true);
    emit changed();
}

void HistoryStore::clearUnpinned()
{
    m_clearedAt = QDateTime::currentMSecsSinceEpoch();
    startBigDelete();
    exec(QStringLiteral("DELETE FROM items WHERE pinned = 0"));
    endBigDelete();
    emit changed();
}

void HistoryStore::clearUnpinned(ClipItem::Kind kind)
{
    const bool images = kind == ClipItem::Kind::Image;
    if (images)
        m_clearedAt = QDateTime::currentMSecsSinceEpoch();
    QSqlQuery query(QSqlDatabase::database(m_connectionName));
    query.prepare(QStringLiteral("DELETE FROM items WHERE pinned = 0 AND kind = ?"));
    query.addBindValue(images ? KindImage : KindText);
    startBigDelete();
    query.exec();
    query.finish();
    endBigDelete();
    emit changed();
}

void HistoryStore::setMaxUnpinned(int maxUnpinned)
{
    m_maxUnpinned = qMax(1, maxUnpinned);
    startBigDelete();
    prune();
    endBigDelete();
    emit changed();
}

void HistoryStore::setMaxImages(int maxImages)
{
    m_maxImages = qMax(0, maxImages);
    startBigDelete();
    prune();
    endBigDelete();
    emit changed();
}

bool HistoryStore::exec(const QString &sql)
{
    QSqlQuery query(QSqlDatabase::database(m_connectionName));
    if (!query.exec(sql)) {
        qWarning("HistoryStore: '%s' failed: %s", qPrintable(sql),
                 qPrintable(query.lastError().text()));
        return false;
    }
    return true;
}

void HistoryStore::prune()
{
    // Images first: they have a smaller limit of their own and also count
    // toward the overall one. The other way round, the overall cut would
    // delete old text to make room for images about to be deleted anyway.
    QSqlQuery query(QSqlDatabase::database(m_connectionName));
    query.prepare(QStringLiteral(
        "DELETE FROM items WHERE pinned = 0 AND kind = ? AND id NOT IN ("
        "  SELECT id FROM items WHERE pinned = 0 AND kind = ?"
        "  ORDER BY created_at DESC, id DESC LIMIT ?)"));
    query.addBindValue(KindImage);
    query.addBindValue(KindImage);
    query.addBindValue(m_maxImages);
    query.exec();

    query.prepare(QStringLiteral(
        "DELETE FROM items WHERE pinned = 0 AND id NOT IN ("
        "  SELECT id FROM items WHERE pinned = 0 ORDER BY created_at DESC, id DESC LIMIT ?)"));
    query.addBindValue(m_maxUnpinned);
    query.exec();

    reclaimSpace();
}

// SQLite overwrites deleted data with zeros, which takes seconds for many
// images. A delete that may be big skips that and gives all free pages back
// instead, so what was deleted doesn't stay in the file either.
void HistoryStore::startBigDelete()
{
    if (m_canReclaim)
        exec(QStringLiteral("PRAGMA secure_delete = FAST"));
}

void HistoryStore::endBigDelete()
{
    exec(QStringLiteral("PRAGMA secure_delete = ON"));
    reclaimSpace(true);
}

qint64 HistoryStore::pragma(const QString &name) const
{
    QSqlQuery query(QSqlDatabase::database(m_connectionName));
    return query.exec(QStringLiteral("PRAGMA ") + name) && query.next() ? query.value(0).toLongLong() : -1;
}

void HistoryStore::reclaimSpace(bool all)
{
    // With auto_vacuum = INCREMENTAL, deleted pages stay in the file and are
    // reused. That keeps a full history (one image in, one out) from
    // rewriting megabytes on every copy, so then it waits until a lot is
    // free. What the user deleted goes at once (all).
    if (!all) {
        if (m_reclaimTimer.isActive())
            return;
        const qint64 freePages = pragma(QStringLiteral("freelist_count"));
        if (!m_canReclaim || freePages < ReclaimMinPages
            || freePages * 4 < pragma(QStringLiteral("page_count")))
            return;
    }
    m_retryMs = ReclaimRetryMs;
    m_reclaimTimer.start(ReclaimPauseMs);
    if (all) {
        m_rewritePending = true;
        m_rewriteTimer.start(RewriteDelayMs);
    }
}

// Gives a few free pages back and leaves the rest to the timer: doing them
// all at once held up the popup, the shortcuts and copies for seconds after
// many images were deleted.
void HistoryStore::reclaimStep()
{
    // Never waits for another program that uses the database: that would hold
    // up the app.
    exec(QStringLiteral("PRAGMA busy_timeout = 0"));
    const qint64 before = pragma(QStringLiteral("freelist_count"));
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    // incremental_vacuum frees one page per (column-less) row it returns,
    // and Qt's driver steps such a statement only once per exec(). So run it
    // once per page, in one transaction so it is quick.
    // Not in a database that couldn't be switched to INCREMENTAL (migrate()).
    if (m_canReclaim && before > 0 && db.transaction()) {
        QSqlQuery query(db);
        query.prepare(QStringLiteral("PRAGMA incremental_vacuum"));
        for (int page = 0; page < ReclaimStepPages && query.exec(); ++page) {
        }
        query.finish();
        if (!db.commit())
            db.rollback();
    }
    const qint64 left = pragma(QStringLiteral("freelist_count"));
    if (left == 0 || !m_canReclaim)
        endReclaim();
    else if (left > 0 && left < before)
        m_reclaimTimer.start(ReclaimPauseMs);
    else
        m_reclaimTimer.start(nextRetry()); // locked, or the disk is full or fails
    exec(QStringLiteral("PRAGMA busy_timeout = 5000")); // Qt's default
}

// The file itself only changes when the WAL file is written back to it. Until
// then both may hold what was deleted.
void HistoryStore::endReclaim()
{
    // 1 = another program is reading the database, -1 = it failed.
    if (pragma(QStringLiteral("wal_checkpoint(TRUNCATE)")) != 0)
        m_reclaimTimer.start(nextRetry());
    else
        m_reclaimTimer.stop();
}

// Longer each time, as the trouble may last.
int HistoryStore::nextRetry()
{
    return std::exchange(m_retryMs, qMin(m_retryMs * 2, MaxRetryMs));
}

// Moving rows between pages leaves pieces of them in the unused parts, which
// only a rewrite of the whole file removes.
void HistoryStore::rewrite()
{
    if (keptPages() > RewriteMaxPages)
        return; // when quitting, perhaps
    if (vacuum())
        m_reclaimTimer.start(ReclaimPauseMs); // for its checkpoint
    else
        m_rewriteTimer.start(nextRetry());
}

bool HistoryStore::vacuum()
{
    exec(QStringLiteral("PRAGMA busy_timeout = 0"));
    const bool ok = exec(QStringLiteral("VACUUM"));
    exec(QStringLiteral("PRAGMA busy_timeout = 5000"));
    if (ok)
        m_rewritePending = false;
    return ok;
}

qint64 HistoryStore::keptPages() const
{
    return pragma(QStringLiteral("page_count")) - pragma(QStringLiteral("freelist_count"));
}

// What is left when the app quits. Rewriting the file also gives back all
// free pages.
void HistoryStore::finishReclaim()
{
    const QDeadlineTimer deadline(ReclaimQuitMs);
    if (m_rewritePending && keptPages() <= QuitRewriteMaxPages)
        vacuum();
    do {
        reclaimStep(); // also checkpoints once nothing is left
    } while (m_reclaimTimer.isActive() && m_reclaimTimer.interval() == ReclaimPauseMs
             && !deadline.hasExpired());
}
