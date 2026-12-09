#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

// Watches the system clipboard and reports every new text or image copy.
class ClipboardWatcher : public QObject
{
    Q_OBJECT

public:
    explicit ClipboardWatcher(QObject *parent = nullptr);

    // Puts text on the clipboard without reporting it as a new copy, so
    // pasting an old item does not reorder the history.
    void setText(const QString &text);
    // The same for an image, given as PNG.
    void setImage(const QByteArray &png);

    // When off, image copies are ignored (and a copy that also offers text,
    // like a browser's "Copy Image", is recorded as that text).
    void setImagesEnabled(bool enabled) { m_imagesEnabled = enabled; }

signals:
    void textCopied(const QString &text);
    // The image as the clipboard offered it (PNG when available), not yet
    // decoded: decoding a large screenshot takes long enough to freeze the
    // app, so it is left to HistoryStore::prepareImage() on another thread.
    void imageCopied(const QByteArray &data);

private slots:
    void onClipboardChanged();

private:
    QString m_ownText;
    bool m_imagesEnabled = true;
};
