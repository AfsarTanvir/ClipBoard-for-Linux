#include "ClipboardWatcher.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QImageReader>
#include <QMimeData>
#include <QRegularExpression>

#include <utility>

namespace {

// KDE/KeePassXC/Bitwarden mark secrets with this MIME type; never store them.
const QString PasswordHintMime = QStringLiteral("x-kde-passwordManagerHint");

// GNOME Files adds this format when files themselves are copied, as opposed to
// a path copied as text. (KDE's application/x-kde4-urilist is not used: KIO
// adds it to copied web links as well.)
const QString GnomeCopiedFilesMime = QStringLiteral("x-special/gnome-copied-files");

const QString PngMime = QStringLiteral("image/png");

// True when files were copied in GNOME Files (Ctrl+C), local or not (smb://,
// sftp://, trash:///).
bool isFileCopy(const QMimeData &mime)
{
    return mime.hasUrls() && mime.hasFormat(GnomeCopiedFilesMime);
}

// True when the copy is a picture: image data with no text (screenshots,
// image editors, Chrome's "Copy image"), or whose only text is the image's
// own address (Firefox's "Copy Image" adds it; on web apps it is often a
// blob: address). Other copies that carry an image as well, like cells
// copied in LibreOffice Calc (offered as a picture too), are text.
bool isImageCopy(const QMimeData &mime)
{
    if (!mime.hasImage())
        return false;
    const QString text = mime.hasText() ? mime.text().trimmed() : QString();
    if (text.isEmpty())
        return true;

    // One word that starts with a URI scheme: https:, file:, blob:, data:...
    static const QRegularExpression address(QStringLiteral(R"(^[A-Za-z][A-Za-z0-9+.-]*:\S+$)"));
    // Firefox also offers <img src=...> as HTML; Calc offers a table, so a
    // cell holding just a link stays text.
    return address.match(text).hasMatch()
        && (!mime.hasHtml() || mime.html().contains(QLatin1String("<img"), Qt::CaseInsensitive));
}

// The bytes of the copied image: PNG if offered (it can then be stored
// without encoding it again), otherwise the first format Qt can read.
QByteArray copiedImageBytes(const QMimeData &mime)
{
    if (mime.hasFormat(PngMime))
        return mime.data(PngMime);
    const QList<QByteArray> readable = QImageReader::supportedMimeTypes();
    for (const QString &format : mime.formats()) {
        if (format.startsWith(QLatin1String("image/")) && readable.contains(format.toLatin1()))
            return mime.data(format);
    }
    return {};
}

} // namespace

ClipboardWatcher::ClipboardWatcher(QObject *parent)
    : QObject(parent)
{
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged,
            this, &ClipboardWatcher::onClipboardChanged);
}

void ClipboardWatcher::setText(const QString &text)
{
    m_ownText = text;
    QGuiApplication::clipboard()->setText(text, QClipboard::Clipboard);
}

void ClipboardWatcher::setImage(const QByteArray &png)
{
    // Only PNG, as stored: every app that pastes images reads it, and
    // offering other formats would mean decoding and re-encoding the image
    // on every paste.
    auto *mime = new QMimeData;
    mime->setData(PngMime, png);
    QGuiApplication::clipboard()->setMimeData(mime, QClipboard::Clipboard);
}

void ClipboardWatcher::onClipboardChanged()
{
    QClipboard *clipboard = QGuiApplication::clipboard();
    const QMimeData *mime = clipboard->mimeData(QClipboard::Clipboard);
    if (!mime)
        return;
    const bool image = m_imagesEnabled && isImageCopy(*mime);
    if (!image && !mime->hasText())
        return;

    // The marker set by setText() applies only to the next text change, even
    // if a filter below skips it, so take it now.
    const QString ownText = std::exchange(m_ownText, QString());

    if (mime->hasFormat(PasswordHintMime)
        && mime->data(PasswordHintMime).trimmed() == QByteArrayLiteral("secret"))
        return;

    // Copying files in a file manager also offers their paths as text.
    // Like Windows, keep only real text: skip file copies.
    if (isFileCopy(*mime))
        return;

    if (image) {
        // setImage() offers only image/png, which hasImage() does not count
        // (it looks for Qt's own image format) when we own the clipboard, so
        // our own pastes already returned above. This is a second guard.
        if (clipboard->ownsClipboard())
            return;
        const QByteArray data = copiedImageBytes(*mime);
        if (!data.isEmpty())
            emit imageCopied(data);
        return;
    }

    const QString text = mime->text();

    // Skip the change we caused ourselves in setText().
    if (!ownText.isNull() && text == ownText)
        return;

    emit textCopied(text);
}
