#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

class QFile;
class QNetworkAccessManager;
class QNetworkReply;
class QWidget;
class SettingsStore;

struct ReleaseAsset {
    QString name;
    QString downloadUrl;
    qint64 size = 0;
    QString sha256; // lowercase 64-hex, empty if missing/invalid
};

struct AvailableUpdate {
    QString version;
    QString tagName;
    QString releaseName;
    QString releaseNotes;
    QString releaseUrl;
    bool hasAsset = false;
    ReleaseAsset asset;
};

QString resolveEffectiveUpdateLanguage(const SettingsStore& settings);
QString localizedReleaseNotes(const QString& body, const QString& language);
bool isTrustedGitHubUrl(const QUrl& url, bool releaseAsset);
bool parseGitHubReleaseJson(
    const QByteArray& payload,
    const QString& currentVersion,
    const QString& language,
    AvailableUpdate* out,
    QString* errorOut);

QString detectInstallationScope(bool isMsixPackaged);
QString updateRetryMarkerPath();
void cleanStagedInstallerDownloads(const QString& currentVersion);
bool verifyFileSha256(const QString& path, const QString& expectedHex);

bool launchInteractiveInstaller(
    const QString& path, const QString& language, QString* errorOut);
bool launchBackgroundSilentInstaller(
    const QString& path,
    const AvailableUpdate& update,
    const QString& language,
    const QString& scope,
    bool isMsixPackaged,
    QString* errorOut);

bool showNativeUpdateDialog(
    QWidget* parent,
    QNetworkAccessManager* network,
    const AvailableUpdate& update,
    const QString& currentVersion,
    const QString& language,
    bool darkTheme,
    bool metered,
    QString* downloadedPathOut);

class BackgroundUpdater : public QObject {
    Q_OBJECT
public:
    explicit BackgroundUpdater(QObject* parent = nullptr);
    ~BackgroundUpdater() override;

    bool start(
        QNetworkAccessManager* network,
        const AvailableUpdate& update,
        const QString& currentVersion,
        const QString& language,
        const QString& scope);
    bool hasReadyUpdate() const { return hasReady_; }
    bool isBusy() const { return busy_; }
    bool installOnClose(bool isMsixPackaged, QString* errorOut = nullptr);
    void cancel();

private:
    void cleanupActiveFolder();

    bool busy_ = false;
    bool hasReady_ = false;
    QString activeFolder_;
    QString activePartPath_;
    QString readyPath_;
    QString readyFolder_;
    AvailableUpdate readyUpdate_;
    QString readyLanguage_;
    QString readyScope_;
    QPointer<QNetworkReply> activeReply_;
    QPointer<QFile> activeFile_;
};
