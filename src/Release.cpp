#include "Release.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSysInfo>

namespace {

constexpr QLatin1String Releases("https://github.com/AfsarTanvir/ClipBoard-for-Linux/releases/");

} // namespace

std::optional<Release> Release::parse(const QByteArray &json, const QString &ubuntuVersion,
                                      const QString &architecture)
{
    const QJsonObject answer = QJsonDocument::fromJson(json).object();
    if (answer.value(QLatin1String("draft")).toBool() || answer.value(QLatin1String("prerelease")).toBool())
        return {};

    static const QRegularExpression versionTag(QStringLiteral(R"(^v?(\d{1,6}\.\d{1,6}\.\d{1,6})$)"));
    const auto tag = versionTag.match(answer.value(QLatin1String("tag_name")).toString());
    const QString page = answer.value(QLatin1String("html_url")).toString();
    if (!tag.hasMatch() || !page.startsWith(Releases))
        return {};

    Release release;
    release.version = QVersionNumber::fromString(tag.captured(1));
    release.page = QUrl(page);
    if (ubuntuVersion.isEmpty())
        return release;

    static const QRegularExpression checksum(QStringLiteral("^sha256:([0-9a-f]{64})$"));
    const QString wanted = QStringLiteral("clipboard-linux_%1_ubuntu%2_%3.deb")
                               .arg(tag.captured(1), ubuntuVersion, architecture);
    const QJsonArray assets = answer.value(QLatin1String("assets")).toArray();
    for (const QJsonValue &value : assets) {
        const QJsonObject asset = value.toObject();
        if (asset.value(QLatin1String("name")).toString() != wanted)
            continue;
        const QString url = asset.value(QLatin1String("browser_download_url")).toString();
        const auto digest = checksum.match(asset.value(QLatin1String("digest")).toString());
        if (url.startsWith(Releases + QLatin1String("download/")) && digest.hasMatch()) {
            release.package = QUrl(url);
            release.packageName = wanted;
            release.sha256 = digest.captured(1).toLatin1();
        }
        break;
    }
    return release;
}

QString Release::ubuntuVersion()
{
    return QSysInfo::productType() == QLatin1String("ubuntu") ? QSysInfo::productVersion() : QString();
}

QString Release::architecture()
{
    // What the app was built for: that is the package it came from.
    const QString cpu = QSysInfo::buildCpuArchitecture();
    if (cpu == QLatin1String("x86_64"))
        return QStringLiteral("amd64");
    return cpu; // "arm64" is the same in both
}
