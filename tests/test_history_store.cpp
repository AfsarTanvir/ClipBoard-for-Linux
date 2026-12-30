#include "HistoryStore.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <atomic>
#include <csignal>
#include <memory>
#include <thread>

#include <sys/resource.h>

namespace {

// A small image with a pattern, so different seeds give different pixels.
QImage testImage(int width, int height, int seed, QImage::Format format = QImage::Format_RGB32)
{
    QImage image(width, height, format);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x)
            image.setPixel(x, y, qRgb((x * 7 + seed) % 256, (y * 13 + seed) % 256, seed % 256));
    }
    return image;
}

QByteArray encoded(const QImage &image, const char *format)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format);
    return bytes;
}

QByteArray pngOf(const QImage &image)
{
    return encoded(image, "PNG");
}

// Random pixels: PNG can't compress them, so the image takes real space.
QImage noiseImage(int width, int height, quint32 seed)
{
    QImage image(width, height, QImage::Format_RGB32);
    QRandomGenerator random(seed);
    for (int y = 0; y < height; ++y) {
        auto *line = reinterpret_cast<quint32 *>(image.scanLine(y));
        for (int x = 0; x < width; ++x)
            line[x] = 0xff000000u | (random.generate() & 0xffffffu);
    }
    return image;
}

qint64 pragma(const QString &dbPath, const QString &name)
{
    qint64 value = -1;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("pragma"));
        db.setDatabaseName(dbPath);
        if (db.open()) {
            QSqlQuery query(db);
            if (query.exec(QStringLiteral("PRAGMA ") + name) && query.next())
                value = query.value(0).toLongLong();
        }
    }
    QSqlDatabase::removeDatabase(QStringLiteral("pragma"));
    return value;
}

} // namespace

class TestHistoryStore : public QObject
{
    Q_OBJECT

private slots:
    void init()
    {
        QVERIFY(m_dir.isValid());
        m_dbPath = m_dir.filePath(QStringLiteral("history-%1.db").arg(++m_counter));
    }

    void addsNewestFirst()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        store.addText(QStringLiteral("first"));
        QThread::msleep(2);
        store.addText(QStringLiteral("second"));

        const auto items = store.items();
        QCOMPARE(items.size(), 2);
        QCOMPARE(items[0].text, QStringLiteral("second"));
        QCOMPARE(items[1].text, QStringLiteral("first"));
    }

    void ignoresBlankText()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        store.addText(QString());
        store.addText(QStringLiteral("   \n\t"));
        QVERIFY(store.items().isEmpty());
    }

    void duplicateMovesToTop()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        store.addText(QStringLiteral("a"));
        QThread::msleep(2);
        store.addText(QStringLiteral("b"));
        QThread::msleep(2);
        store.addText(QStringLiteral("a"));

        const auto items = store.items();
        QCOMPARE(items.size(), 2);
        QCOMPARE(items[0].text, QStringLiteral("a"));
        QCOMPARE(items[1].text, QStringLiteral("b"));
    }

    void capsUnpinnedButKeepsPinned()
    {
        HistoryStore store(m_dbPath, 3);
        QVERIFY(store.open());
        store.addText(QStringLiteral("keep me"));
        store.setPinned(store.items().first().id, true);

        for (int i = 0; i < 5; ++i) {
            QThread::msleep(2);
            store.addText(QStringLiteral("item %1").arg(i));
        }

        const auto items = store.items();
        QCOMPARE(items.size(), 4); // 3 unpinned + 1 pinned
        QCOMPARE(items[0].text, QStringLiteral("item 4"));
        QCOMPARE(items.last().text, QStringLiteral("keep me"));
        QVERIFY(items.last().pinned);
    }

    void clearUnpinnedKeepsPinned()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        store.addText(QStringLiteral("pinned"));
        store.setPinned(store.items().first().id, true);
        store.addText(QStringLiteral("loose"));

        store.clearUnpinned();

        const auto items = store.items();
        QCOMPARE(items.size(), 1);
        QCOMPARE(items[0].text, QStringLiteral("pinned"));
    }

    void removeDeletesOneItem()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        store.addText(QStringLiteral("x"));
        store.addText(QStringLiteral("y"));
        const qint64 id = store.items().first().id;

        store.remove(id);

        const auto items = store.items();
        QCOMPARE(items.size(), 1);
        QVERIFY(items[0].id != id);
    }

    void survivesReopen()
    {
        {
            HistoryStore store(m_dbPath);
            QVERIFY(store.open());
            store.addText(QStringLiteral("persisted"));
            store.setPinned(store.items().first().id, true);
        }
        HistoryStore reopened(m_dbPath);
        QVERIFY(reopened.open());
        const auto items = reopened.items();
        QCOMPARE(items.size(), 1);
        QCOMPARE(items[0].text, QStringLiteral("persisted"));
        QVERIFY(items[0].pinned);
    }

    void addsImage()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        const QImage image = testImage(64, 32, 1);
        store.addImage(image);

        const auto items = store.items();
        QCOMPARE(items.size(), 1);
        QCOMPARE(items[0].kind, ClipItem::Kind::Image);
        QCOMPARE(items[0].imageSize, QSize(64, 32));
        QVERIFY(items[0].text.isEmpty());

        const QImage stored = QImage::fromData(store.imageData(items[0].id), "PNG");
        QCOMPARE(stored.convertToFormat(QImage::Format_RGB32), image);
        QCOMPARE(store.thumbnail(items[0].id).size(), QSize(64, 32));
    }

    void keepsGivenPng()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        const QImage image = testImage(40, 30, 2);
        const QByteArray png = pngOf(image);
        store.addImage(image, png);
        QCOMPARE(store.imageData(store.items().first().id), png);
    }

    void textHasNoImageData()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        store.addText(QStringLiteral("text"));
        const ClipItem item = store.items().first();
        QCOMPARE(item.kind, ClipItem::Kind::Text);
        QVERIFY(item.imageSize.isEmpty());
        QVERIFY(store.imageData(item.id).isEmpty());
        QVERIFY(store.thumbnail(item.id).isNull());
    }

    void thumbnailIsSmall()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        store.addImage(testImage(2000, 500, 3));

        const QImage thumbnail = store.thumbnail(store.items().first().id);
        QVERIFY(!thumbnail.isNull());
        QVERIFY(thumbnail.width() <= HistoryStore::ThumbnailMaxSize.width());
        QVERIFY(thumbnail.height() <= HistoryStore::ThumbnailMaxSize.height());
        QCOMPARE(thumbnail.width(), HistoryStore::ThumbnailMaxSize.width()); // 4:1 is wider than the box
        QCOMPARE(thumbnail.height(), 180);
    }

    void duplicateImageMovesToTop()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        store.addImage(testImage(16, 16, 4));
        QThread::msleep(2);
        store.addText(QStringLiteral("between"));
        QThread::msleep(2);
        // Same pixels in another format, as a different app would offer them.
        store.addImage(testImage(16, 16, 4).convertToFormat(QImage::Format_ARGB32));

        const auto items = store.items();
        QCOMPARE(items.size(), 2);
        QCOMPARE(items[0].kind, ClipItem::Kind::Image);
        QCOMPARE(items[1].text, QStringLiteral("between"));
    }

    void ignoresNullImage()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        QSignalSpy spy(&store, &HistoryStore::changed);
        store.addImage(QImage());
        QVERIFY(store.items().isEmpty());
        QCOMPARE(spy.count(), 0);
    }

    void capsImagesButKeepsPinned()
    {
        HistoryStore store(m_dbPath, 10, 2);
        QVERIFY(store.open());
        store.addImage(testImage(8, 8, 10));
        store.setPinned(store.items().first().id, true);

        for (int i = 0; i < 4; ++i) {
            QThread::msleep(2);
            store.addImage(testImage(8, 8, 20 + i));
            store.addText(QStringLiteral("text %1").arg(i));
        }

        int unpinnedImages = 0;
        int texts = 0;
        bool pinnedKept = false;
        for (const ClipItem &item : store.items()) {
            if (item.kind == ClipItem::Kind::Text)
                ++texts;
            else if (item.pinned)
                pinnedKept = true;
            else
                ++unpinnedImages;
        }
        QCOMPARE(unpinnedImages, 2);
        QCOMPARE(texts, 4);
        QVERIFY(pinnedKept);
    }

    void imagesCountTowardMaxItems()
    {
        HistoryStore store(m_dbPath, 2, 5);
        QVERIFY(store.open());
        store.addText(QStringLiteral("old"));
        QThread::msleep(2);
        store.addImage(testImage(8, 8, 30));
        QThread::msleep(2);
        store.addImage(testImage(8, 8, 31));

        const auto items = store.items();
        QCOMPARE(items.size(), 2);
        QCOMPARE(items[0].kind, ClipItem::Kind::Image);
        QCOMPARE(items[1].kind, ClipItem::Kind::Image);
    }

    void zeroMaxImagesSavesNone()
    {
        HistoryStore store(m_dbPath, 100, 0);
        QVERIFY(store.open());
        store.addImage(testImage(8, 8, 40));
        QVERIFY(store.items().isEmpty());
    }

    void imageSurvivesReopen()
    {
        const QImage image = testImage(20, 10, 50);
        {
            HistoryStore store(m_dbPath);
            QVERIFY(store.open());
            store.addImage(image);
        }
        HistoryStore reopened(m_dbPath);
        QVERIFY(reopened.open());
        const auto items = reopened.items();
        QCOMPARE(items.size(), 1);
        QCOMPARE(items[0].imageSize, QSize(20, 10));
        QCOMPARE(QImage::fromData(reopened.imageData(items[0].id), "PNG")
                     .convertToFormat(QImage::Format_RGB32),
                 image);
    }

    // A history saved by 0.2 (text only, no schema version) keeps its items
    // and can store images after the upgrade.
    void upgradesTextOnlyDatabase()
    {
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("old"));
            db.setDatabaseName(m_dbPath);
            QVERIFY(db.open());
            QSqlQuery query(db);
            QVERIFY(query.exec(QStringLiteral("PRAGMA journal_mode=WAL")));
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE items (id INTEGER PRIMARY KEY AUTOINCREMENT, content TEXT NOT NULL,"
                " hash TEXT NOT NULL UNIQUE, pinned INTEGER NOT NULL DEFAULT 0,"
                " created_at INTEGER NOT NULL)")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO items (content, hash, pinned, created_at) VALUES ('old text', 'h', 1, 1000)")));
            db.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("old"));

        {
            HistoryStore store(m_dbPath);
            QVERIFY(store.open());
            auto items = store.items();
            QCOMPARE(items.size(), 1);
            QCOMPARE(items[0].text, QStringLiteral("old text"));
            QCOMPARE(items[0].kind, ClipItem::Kind::Text);
            QVERIFY(items[0].pinned);

            store.addImage(testImage(8, 8, 60));
            items = store.items();
            QCOMPARE(items.size(), 2);
            QCOMPARE(items[0].kind, ClipItem::Kind::Image);
        }

        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("check"));
            db.setDatabaseName(m_dbPath);
            QVERIFY(db.open());
            QSqlQuery query(db);
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version")) && query.next());
            QCOMPARE(query.value(0).toInt(), 1);
            QVERIFY(query.exec(QStringLiteral("PRAGMA auto_vacuum")) && query.next());
            QCOMPARE(query.value(0).toInt(), 2); // INCREMENTAL, switched on by the upgrade
            query.finish();
            db.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("check"));

        // Opening again must not migrate twice.
        HistoryStore again(m_dbPath);
        QVERIFY(again.open());
        QCOMPARE(again.items().size(), 2);
    }

    // Images are cut to their own limit before the overall one, so old text
    // is not deleted to make room for images that go anyway.
    void pruningImagesKeepsText()
    {
        HistoryStore store(m_dbPath, 3, 1);
        QVERIFY(store.open());
        store.addText(QStringLiteral("text 2"));
        QThread::msleep(2);
        store.addText(QStringLiteral("text 1"));
        QThread::msleep(2);
        store.addImage(testImage(8, 8, 80));
        QThread::msleep(2);
        store.addImage(testImage(8, 8, 81));

        const auto items = store.items();
        QCOMPARE(items.size(), 3);
        QCOMPARE(items[0].kind, ClipItem::Kind::Image);
        QCOMPARE(items[1].text, QStringLiteral("text 1"));
        QCOMPARE(items[2].text, QStringLiteral("text 2"));
    }

    void setMaxImagesPrunes()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        for (int i = 0; i < 3; ++i) {
            QThread::msleep(2);
            store.addImage(testImage(8, 8, 90 + i));
        }
        store.addText(QStringLiteral("text"));

        store.setMaxImages(1);
        QCOMPARE(store.items().size(), 2);
        store.setMaxImages(0);
        QCOMPARE(store.items().size(), 1);
        QCOMPARE(store.items().first().kind, ClipItem::Kind::Text);
        store.addImage(testImage(8, 8, 95)); // not saved while maxImages is 0
        QCOMPARE(store.items().size(), 1);
    }

    // A tiny file that claims a huge size is refused from its header,
    // before anything is decoded.
    void refusesHugeImageBeforeDecoding()
    {
        QImage huge(8000, 7000, QImage::Format_Mono); // 56 megapixels, but a small PNG
        huge.fill(0);
        const QByteArray png = pngOf(huge);
        QVERIFY(png.size() < 1024 * 1024);
        QVERIFY(!HistoryStore::prepareImage(png).isValid());
        QVERIFY(!HistoryStore::prepareImage(huge).isValid());
    }

    void refusesPngOverByteLimit()
    {
        QByteArray png = pngOf(testImage(4, 4, 96));
        png.append(QByteArray(HistoryStore::MaxImageBytes, 'x'));
        QVERIFY(!HistoryStore::prepareImage(png).isValid());
        QVERIFY(!HistoryStore::prepareImage(testImage(4, 4, 96), png).isValid());
    }

    void storesOtherFormatsAsPng()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        const QImage image = testImage(30, 20, 97);
        const PreparedImage fromBmp = HistoryStore::prepareImage(encoded(image, "BMP"));
        QVERIFY(fromBmp.isValid());
        QCOMPARE(fromBmp.size, QSize(30, 20));
        store.addImage(fromBmp);
        // A png argument that isn't PNG is ignored, and the image encoded.
        store.addImage(testImage(30, 20, 98), QByteArrayLiteral("not a png"));

        for (const ClipItem &item : store.items()) {
            const QByteArray data = store.imageData(item.id);
            QVERIFY(data.startsWith("\x89PNG"));
            QVERIFY(!QImage::fromData(data, "PNG").isNull());
        }
        QCOMPARE(store.items().size(), 2);
        QVERIFY(!HistoryStore::prepareImage(QByteArrayLiteral("not an image")).isValid());
    }

    // Images are prepared off the GUI thread and may finish out of order;
    // the copy time decides their place.
    void keepsCopyOrder()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const PreparedImage first = HistoryStore::prepareImage(testImage(8, 8, 100));
        const PreparedImage second = HistoryStore::prepareImage(testImage(8, 8, 101));
        store.addImage(second, now + 20);
        store.addImage(first, now + 10);
        store.addImage(second, now + 5); // an earlier copy of it, finishing late

        const auto items = store.items();
        QCOMPARE(items.size(), 2);
        QCOMPARE(items[0].createdAt, now + 20);
        QCOMPARE(items[1].createdAt, now + 10);
    }

    void dropsImageCopiedBeforeClear()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        const qint64 copiedAt = QDateTime::currentMSecsSinceEpoch();
        QThread::msleep(2);
        store.clearUnpinned();
        store.addImage(HistoryStore::prepareImage(testImage(8, 8, 110)), copiedAt);
        QVERIFY(store.items().isEmpty());
    }

    void clearsOneKind()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        store.addText(QStringLiteral("pinned text"));
        store.setPinned(store.items().first().id, true);
        store.addImage(testImage(8, 8, 120));
        store.setPinned(store.items().first().id, true);
        store.addText(QStringLiteral("text"));
        store.addImage(testImage(8, 8, 121));

        store.clearUnpinned(ClipItem::Kind::Image);
        QCOMPARE(store.items().size(), 3);
        store.clearUnpinned(ClipItem::Kind::Text);
        const auto items = store.items();
        QCOMPARE(items.size(), 2);
        QVERIFY(items[0].pinned && items[1].pinned);
    }

    // After many megabytes of images are cleared, the file shrinks.
    void givesSpaceBackAfterClear()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        for (quint32 i = 0; i < 3; ++i)
            store.addImage(noiseImage(1000, 800, i));
        const qint64 full = pragma(m_dbPath, QStringLiteral("page_count"));
        QVERIFY2(full > 1200, qPrintable(QString::number(full)));

        store.clearUnpinned();
        // In steps, so the app keeps responding meanwhile.
        QVERIFY(pragma(m_dbPath, QStringLiteral("page_count")) > full / 2);
        store.addText(QStringLiteral("copied meanwhile"));
        QTRY_VERIFY(pragma(m_dbPath, QStringLiteral("page_count")) < full / 4);
        QTRY_COMPARE(pragma(m_dbPath, QStringLiteral("freelist_count")), 0);
        QCOMPARE(store.items().size(), 1);
    }

    // Big deletes skip SQLite's overwriting with zeros.
    void deletedItemsLeaveTheFile_data()
    {
        QTest::addColumn<QString>("how");
        QTest::addColumn<bool>("quit"); // right away, or the app keeps running
        for (const char *how : {"clear", "clear text", "lower limit"}) {
            QTest::addRow("%s", how) << QString::fromLatin1(how) << false;
            QTest::addRow("%s, quit", how) << QString::fromLatin1(how) << true;
        }
        QTest::newRow("remove, quit") << QStringLiteral("remove") << true;
    }

    void deletedItemsLeaveTheFile()
    {
        QFETCH(QString, how);
        QFETCH(bool, quit);
        const QString secret = QStringLiteral("a-secret-nobody-may-find ").repeated(20'000);
        const auto secretsOnDisk = [this] {
            qsizetype count = 0;
            for (const char *suffix : {"", "-wal"}) {
                QFile file(m_dbPath + QLatin1String(suffix));
                if (file.open(QIODevice::ReadOnly))
                    count += file.readAll().count("a-secret-nobody-may-find");
            }
            return count;
        };
        auto store = std::make_unique<HistoryStore>(m_dbPath);
        QVERIFY(store->open());
        for (int i = 0; i < 10; ++i)
            store->addText(QString::number(i) + secret);
        QThread::msleep(2);
        for (int i = 0; i < 20; ++i)
            store->addText(QString::number(i).repeated(3000));
        QVERIFY(secretsOnDisk() > 100'000);
        if (how == QLatin1String("clear")) {
            store->clearUnpinned();
        } else if (how == QLatin1String("clear text")) {
            store->clearUnpinned(ClipItem::Kind::Text);
        } else if (how == QLatin1String("lower limit")) {
            store->setMaxUnpinned(5);
        } else {
            const QList<ClipItem> items = store->items();
            for (const ClipItem &item : items) {
                if (item.text.contains(secret))
                    store->remove(item.id);
            }
        }
        if (quit)
            store.reset();
        QTRY_COMPARE(secretsOnDisk(), 0);
        if (quit) {
            store = std::make_unique<HistoryStore>(m_dbPath);
            QVERIFY(store->open());
        }
        QCOMPARE(store->items().size(), how.startsWith(QLatin1String("clear")) ? 0
                                            : how == QLatin1String("remove")   ? 20
                                                                               : 5);
    }

    // Too little to free a whole page.
    void aShortDeletedTextLeavesTheFile_data()
    {
        QTest::addColumn<bool>("clear");
        QTest::newRow("clear") << true;
        QTest::newRow("remove") << false;
    }

    void aShortDeletedTextLeavesTheFile()
    {
        QFETCH(bool, clear);
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        store.addText(QStringLiteral("my-password"));
        QVERIFY(onDisk("my-password"));
        if (clear)
            store.clearUnpinned();
        else
            store.remove(store.items().constFirst().id);
        QTRY_VERIFY(!onDisk("my-password"));
    }

    void waitsForAnotherReader()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        store.addText(QStringLiteral("my-password"));
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("reader"));
            db.setDatabaseName(m_dbPath);
            QVERIFY(db.open());
            QVERIFY(db.transaction());
            QSqlQuery query(db);
            QVERIFY(query.exec(QStringLiteral("SELECT content FROM items")) && query.next());
            QElapsedTimer timer;
            timer.start();
            store.clearUnpinned();
            QTest::qWait(200);
            QVERIFY(timer.elapsed() < 1500); // the app isn't held up
            QVERIFY(onDisk("my-password"));
            query.finish();
            db.rollback();
            db.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("reader"));
        QTRY_VERIFY(!onDisk("my-password"));
    }

    void triesAgainAfterAFailedWrite()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        QTest::qWait(100); // open() cleans up too
        store.addText(QStringLiteral("my-password"));
        store.remove(store.items().constFirst().id);
        rlimit limit;
        QCOMPARE(getrlimit(RLIMIT_FSIZE, &limit), 0);
        const rlimit none{0, limit.rlim_max};
        const auto old = std::signal(SIGXFSZ, SIG_IGN);
        QCOMPARE(setrlimit(RLIMIT_FSIZE, &none), 0);
        QTest::qWait(200);
        setrlimit(RLIMIT_FSIZE, &limit);
        std::signal(SIGXFSZ, old);
        QVERIFY(onDisk("my-password"));
        QTRY_VERIFY(!onDisk("my-password"));
    }

    // It takes a while for a long history, and the app can't be started again
    // meanwhile.
    void quittingRewritesOnlyAfterADelete()
    {
        // Every VACUUM changes this number.
        const auto version = [this] { return pragma(m_dbPath, QStringLiteral("schema_version")); };
        {
            HistoryStore store(m_dbPath);
            QVERIFY(store.open());
            store.addText(QStringLiteral("one"));
            store.addText(QStringLiteral("two"));
        }
        const qint64 before = version();
        {
            HistoryStore store(m_dbPath);
            QVERIFY(store.open());
            store.addText(QStringLiteral("three"));
        }
        QCOMPARE(version(), before);
        {
            HistoryStore store(m_dbPath);
            QVERIFY(store.open());
            store.remove(store.items().constFirst().id);
        }
        QVERIFY(version() != before);
    }

    // The history must not leave its private folder, not even for a moment.
    void makesNoTemporaryFiles()
    {
        std::atomic<bool> done = false;
        QString found;
        std::thread watcher([&] {
            while (!done && found.isEmpty()) {
                const QDir folder(QStringLiteral("/proc/self/fd"));
                const QStringList files = folder.entryList(QDir::Files | QDir::System);
                for (const QString &file : files) {
                    const QString target = QFile::symLinkTarget(folder.filePath(file));
                    if (target.contains(QLatin1String("etilqs"))) // SQLite's name for them
                        found = target;
                }
            }
        });
        const auto stop = [&] {
            done = true;
            if (watcher.joinable())
                watcher.join();
        };
        const auto stopOnFailure = qScopeGuard(stop);
        for (const bool quit : {false, true}) {
            HistoryStore store(m_dbPath);
            QVERIFY(store.open());
            for (int i = 0; i < 7; ++i) // 3.5 MB: more than SQLite's cache
                store.addText(QString::number(i + quit * 10).repeated(500'000));
            store.addText(QStringLiteral("deleted"));
            store.remove(store.items().constFirst().id);
            if (!quit)
                QTest::qWait(2500); // rewritten while running
        }
        stop();
        QCOMPARE(found, QString());
    }

    // SQLite leaves copies of moved rows in the unused parts of pages.
    void noPiecesOfDeletedTextsStay()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        QRandomGenerator random(36); // rare: 1 of 60 seeds left pieces
        const auto mark = [](int i) { return QStringLiteral("<%1>").arg(i, 4, 10, QLatin1Char('0')); };
        for (int i = 0; i < 300; ++i)
            store.addText(mark(i).repeated(random.bounded(50, 150)));
        for (int i = 0; i < 30; ++i) {
            const QList<ClipItem> items = store.items();
            store.remove(items.at(random.bounded(int(items.size()))).id);
        }
        QTest::qWait(2500); // it waits until the user stops deleting
        QFile file(m_dbPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray content = file.readAll();
        QStringList kept;
        for (const ClipItem &item : store.items())
            kept << item.text.left(6);
        QCOMPARE(kept.size(), 70);
        for (int i = 200; i < 300; ++i) // the others went by themselves
            QVERIFY2(kept.contains(mark(i)) || !content.contains(mark(i).toLatin1()), qPrintable(mark(i)));
    }

    // The reader made the store wait; a delete then, or quitting, must not.
    void deletesWhileWaitingForAReader_data()
    {
        QTest::addColumn<bool>("quit");
        QTest::newRow("keeps running") << false;
        QTest::newRow("quits") << true;
    }

    void deletesWhileWaitingForAReader()
    {
        QFETCH(bool, quit);
        auto store = std::make_unique<HistoryStore>(m_dbPath);
        QVERIFY(store->open());
        // More is kept than deleted, and it takes several steps.
        for (quint32 i = 0; i < 4; ++i)
            store->addImage(noiseImage(1000, 1000, i));
        for (qint64 id : {store->items().at(0).id, store->items().at(1).id, store->items().at(2).id})
            store->setPinned(id, true);
        const QString secret = QStringLiteral("a-secret-nobody-may-find ").repeated(20'000);
        for (int i = 0; i < 12; ++i)
            store->addText(QString::number(i) + secret);
        store->addText(QStringLiteral("first"));
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("reader"));
            db.setDatabaseName(m_dbPath);
            QVERIFY(db.open());
            QVERIFY(db.transaction());
            QSqlQuery query(db);
            QVERIFY(query.exec(QStringLiteral("SELECT id FROM items")) && query.next());
            store->remove(store->items().constFirst().id);
            QTest::qWait(100); // now it waits
            query.finish();
            db.rollback();
            db.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("reader"));
        store->clearUnpinned(ClipItem::Kind::Text);
        if (quit) {
            store.reset();
            QVERIFY(!onDisk("a-secret-nobody-may-find"));
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(!onDisk("a-secret-nobody-may-find"), 1500); // not 2 s per step
        }
    }

    // The VACUUM that switches an old database over may fail (disk full).
    void worksWithoutAutoVacuum()
    {
        {
            HistoryStore store(m_dbPath);
            QVERIFY(store.open());
        }
        sql({QStringLiteral("PRAGMA journal_mode = DELETE"), QStringLiteral("PRAGMA auto_vacuum = NONE"),
             QStringLiteral("VACUUM")});
        QCOMPARE(pragma(m_dbPath, QStringLiteral("auto_vacuum")), 0);
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        for (quint32 i = 0; i < 3; ++i)
            store.addImage(noiseImage(1000, 800, i));
        store.clearUnpinned();
        QVERIFY(pragma(m_dbPath, QStringLiteral("freelist_count")) > 1000);
        store.addText(QStringLiteral("text"));
        QCOMPARE(store.items().size(), 1);
    }

    void givesSpaceBackAfterQuittingHalfWay()
    {
        {
            HistoryStore store(m_dbPath);
            QVERIFY(store.open());
            for (quint32 i = 0; i < 3; ++i)
                store.addImage(noiseImage(1000, 800, i));
        }
        sql({QStringLiteral("DELETE FROM items")}); // killed right after this
        QVERIFY(pragma(m_dbPath, QStringLiteral("freelist_count")) > 1000);
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        QTRY_COMPARE(pragma(m_dbPath, QStringLiteral("freelist_count")), 0);
    }

    void onlyTheUserCanReadIt_data()
    {
        QTest::addColumn<bool>("existing");
        QTest::newRow("new") << false;
        QTest::newRow("made by an earlier version") << true;
    }

    void onlyTheUserCanReadIt()
    {
        QFETCH(bool, existing);
        const QString folder = m_dir.filePath(existing ? QStringLiteral("old") : QStringLiteral("new"));
        const QString path = folder + QStringLiteral("/history.db");
        constexpr QFile::Permissions Others = QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup
            | QFile::ReadOther | QFile::WriteOther | QFile::ExeOther;
        if (existing) {
            HistoryStore store(path);
            QVERIFY(store.open());
            store.addText(QStringLiteral("kept"));
            for (const char *suffix : {"", "-wal", "-shm"})
                QVERIFY(QFile::setPermissions(path + QLatin1String(suffix), QFile::ReadOwner
                                              | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther));
            QVERIFY(QFile::setPermissions(folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                                          | QFile::ReadOther | QFile::ExeOther));
        }
        HistoryStore store(path);
        QVERIFY(store.open());
        store.addText(QStringLiteral("secret"));
        QCOMPARE(store.items().size(), existing ? 2 : 1);
        QVERIFY(!(QFile::permissions(folder) & Others));
        for (const char *suffix : {"", "-wal", "-shm"}) {
            const QString file = path + QLatin1String(suffix);
            QVERIFY2(QFile::exists(file), qPrintable(file));
            QVERIFY2(!(QFile::permissions(file) & Others), qPrintable(file));
        }
    }

    void emitsChanged()
    {
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        QSignalSpy spy(&store, &HistoryStore::changed);
        store.addText(QStringLiteral("hello"));
        store.addImage(testImage(4, 4, 70));
        store.clearUnpinned();
        QCOMPARE(spy.count(), 3);
    }

private:
    bool onDisk(const char *text) const
    {
        for (const char *suffix : {"", "-wal"}) {
            QFile file(m_dbPath + QLatin1String(suffix));
            if (file.open(QIODevice::ReadOnly) && file.readAll().contains(text))
                return true;
        }
        return false;
    }

    // On a connection of its own, while no store is open.
    void sql(const QStringList &statements)
    {
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("sql"));
            db.setDatabaseName(m_dbPath);
            QVERIFY(db.open());
            for (const QString &statement : statements) {
                QSqlQuery query(db);
                QVERIFY2(query.exec(statement), qPrintable(statement));
            }
        }
        QSqlDatabase::removeDatabase(QStringLiteral("sql"));
    }

    QTemporaryDir m_dir;
    QString m_dbPath;
    int m_counter = 0;
};

QTEST_GUILESS_MAIN(TestHistoryStore)
#include "test_history_store.moc"
