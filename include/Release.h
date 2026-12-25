#pragma once

#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QVersionNumber>

#include <optional>

// A published version of the app, as GitHub's "latest release" describes it.
struct Release
{
    QVersionNumber version;
    QUrl page; // for people, in the browser
    // The .deb for the Ubuntu version asked for; empty if there is none.
    QUrl package;
    QString packageName;
    QByteArray sha256; // of the package, as lower-case hex

    // Reads GitHub's answer. Nothing for drafts, previews, tags that aren't
    // a version and anything that isn't a release of this app. A package
    // without a checksum, or from anywhere but this app's releases, is left
    // out.
    static std::optional<Release> parse(const QByteArray &json, const QString &ubuntuVersion,
                                        const QString &architecture);

    // This computer, as package names spell it: "26.04" (empty if it isn't
    // Ubuntu) and "amd64".
    static QString ubuntuVersion();
    static QString architecture();

    bool operator==(const Release &) const = default;
};
