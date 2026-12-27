#include "updater.h"

#include "fluent_icons.h"
#include "fluent_theme.h"
#include "settings_store.h"
#include "window_chrome.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextBrowser>
#include <QTextDocument>
#include <QUuid>
#include <QVBoxLayout>
#include <QVersionNumber>
#include <algorithm>
#include <memory>
#include <windows.h>
#include <shellapi.h>

namespace {

constexpr qint64 kMaxReleaseJsonBytes = 2LL * 1024LL * 1024LL;
constexpr qint64 kStaleCacheSeconds = 7LL * 86400LL;
constexpr const wchar_t* kUninstallSubkey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{7C2F9A4E-3B71-4E0C-9D2A-5F6B1A8C0E11}_is1";
constexpr const char* kGitHubRepo = "loselessss/Leaflet";

const QRegularExpression& versionTagRe() {
    static const QRegularExpression re(QStringLiteral(R"(^v?(\d+\.\d+\.\d+)$)"));
    return re;
}

const QRegularExpression& installerNameRe() {
    static const QRegularExpression re(
        QStringLiteral(R"(^(?:Leaflet|sPDF)_Setup_(\d+\.\d+\.\d+)\.exe$)"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

const QRegularExpression& sha256DigestRe() {
    static const QRegularExpression re(QStringLiteral(R"(^sha256:([0-9a-fA-F]{64})$)"));
    return re;
}

QString localDataRoot() {
    const QString local = qEnvironmentVariable("LOCALAPPDATA");
    if (!local.isEmpty()) return QDir(local).filePath(QStringLiteral("sPDF"));
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
}

QString installerCacheRoot() {
    return QDir(localDataRoot()).filePath(QStringLiteral("installer-cache"));
}

QString tempUpdatesDir() {
    return QDir(QDir::tempPath()).filePath(QStringLiteral("sPDF/updates"));
}

QString readRegistryString(HKEY hive, const wchar_t* subkey, const wchar_t* valueName, REGSAM extraFlags = 0) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(hive, subkey, 0, KEY_READ | extraFlags, &hKey) != ERROR_SUCCESS) {
        return {};
    }
    DWORD type = 0;
    DWORD byteSize = 0;
    QString out;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &byteSize) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && byteSize >= sizeof(wchar_t)) {
        std::wstring buf((byteSize / sizeof(wchar_t)) + 1, L'\0');
        if (RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &byteSize) == ERROR_SUCCESS) {
            out = QString::fromWCharArray(buf.c_str()).trimmed();
        }
    }
    RegCloseKey(hKey);
    return out;
}

QString sizeText(qint64 bytes) {
    if (bytes <= 0) return QStringLiteral("크기 정보 없음");
    return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
}

bool atomicMoveReplace(const QString& srcPath, const QString& dstPath) {
    const std::wstring wSrc = QDir::toNativeSeparators(srcPath).toStdWString();
    const std::wstring wDst = QDir::toNativeSeparators(dstPath).toStdWString();
    return MoveFileExW(wSrc.c_str(), wDst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

QString quoteWindowsArg(const QString& arg) {
    if (arg.isEmpty()) return QStringLiteral("\"\"");
    if (!arg.contains(QLatin1Char(' ')) && !arg.contains(QLatin1Char('\t')) && !arg.contains(QLatin1Char('"'))) {
        return arg;
    }
    QString out = QStringLiteral("\"");
    int backslashes = 0;
    for (const QChar ch : arg) {
        if (ch == QLatin1Char('\\')) {
            ++backslashes;
        } else if (ch == QLatin1Char('"')) {
            out.append(QString(backslashes * 2 + 1, QLatin1Char('\\')));
            out.append(QLatin1Char('"'));
            backslashes = 0;
        } else {
            if (backslashes > 0) out.append(QString(backslashes, QLatin1Char('\\')));
            backslashes = 0;
            out.append(ch);
        }
    }
    if (backslashes > 0) out.append(QString(backslashes * 2, QLatin1Char('\\')));
    out.append(QLatin1Char('"'));
    return out;
}

QString canonicalLower(const QString& path) {
    const QFileInfo fi(path);
    const QString canon = fi.canonicalFilePath();
    return QDir::cleanPath(canon.isEmpty() ? fi.absoluteFilePath() : canon).toLower();
}

} // namespace

QString resolveEffectiveUpdateLanguage(const SettingsStore& settings) {
    // 1. Explicit ui_language in ~/.spdf.json takes precedence.
    const QString settingsFile = QDir::home().filePath(QStringLiteral(".spdf.json"));
    QFile f(settingsFile);
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (doc.isObject() && doc.object().contains(QStringLiteral("ui_language"))) {
            return settings.uiLanguage();
        }
    }
    // 2. Installer registry UILanguage (HKCU then HKLM).
    for (HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        const QString regLang = readRegistryString(hive, L"Software\\sPDF", L"UILanguage").toLower();
        if (regLang == QLatin1String("ko") || regLang == QLatin1String("en")) {
            return regLang;
        }
    }
    // 3. System locale fallback.
    return (QLocale::system().language() == QLocale::Korean)
               ? QStringLiteral("ko")
               : QStringLiteral("en");
}

QString localizedReleaseNotes(const QString& body, const QString& language) {
    if (body.isEmpty()) return {};
    static const QRegularExpression blockRe(
        QStringLiteral(R"(<!--\s*spdf-release-notes:start:(en|ko)\s*-->(.*?)<!--\s*spdf-release-notes:end:\1\s*-->)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);

    QString enBlock;
    QString koBlock;
    QString firstBlock;
    auto it = blockRe.globalMatch(body);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString lang = m.captured(1).toLower();
        const QString text = m.captured(2).trimmed();
        if (firstBlock.isEmpty() && !text.isEmpty()) firstBlock = text;
        if (lang == QLatin1String("en")) enBlock = text;
        if (lang == QLatin1String("ko")) koBlock = text;
    }
    if (firstBlock.isEmpty() && enBlock.isEmpty() && koBlock.isEmpty()) {
        return body.trimmed();
    }
    const QString req = language.toLower();
    if (req == QLatin1String("ko") && !koBlock.isEmpty()) return koBlock;
    if (req == QLatin1String("en") && !enBlock.isEmpty()) return enBlock;
    if (!enBlock.isEmpty()) return enBlock;
    return firstBlock;
}

bool isTrustedGitHubUrl(const QUrl& url, bool releaseAsset) {
    if (!url.isValid()) return false;
    if (url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) return false;
    if (url.host().compare(QStringLiteral("github.com"), Qt::CaseInsensitive) != 0) return false;
    if (url.hasQuery() || url.hasFragment()) return false;
    QString path = url.path();
    if (!path.endsWith(QLatin1Char('/'))) path.append(QLatin1Char('/'));
    const QString expectedPrefix = QStringLiteral("/%1/releases/").arg(QString::fromLatin1(kGitHubRepo));
    if (!path.startsWith(expectedPrefix, Qt::CaseInsensitive)) return false;
    if (releaseAsset && !path.contains(QStringLiteral("/download/"), Qt::CaseInsensitive)) return false;
    return true;
}

bool parseGitHubReleaseJson(
    const QByteArray& payload,
    const QString& currentVersion,
    const QString& language,
    AvailableUpdate* out,
    QString* errorOut) {
    if (payload.size() > kMaxReleaseJsonBytes) {
        if (errorOut) *errorOut = QStringLiteral("GitHub 릴리스 응답이 허용 크기를 초과했습니다.");
        return false;
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(payload, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("GitHub 릴리스 응답을 읽지 못했습니다: %1").arg(pe.errorString());
        return false;
    }
    const QJsonObject data = doc.object();
    const QString tagName = data.value(QStringLiteral("tag_name")).toString().trimmed();
    const auto tagMatch = versionTagRe().match(tagName);
    if (!tagMatch.hasMatch()) {
        if (errorOut) *errorOut = QStringLiteral("GitHub 릴리스 태그 형식이 올바르지 않습니다: %1").arg(tagName);
        return false;
    }
    const QString latestVersion = tagMatch.captured(1);
    const QVersionNumber curVer = QVersionNumber::fromString(currentVersion);
    const QVersionNumber remVer = QVersionNumber::fromString(latestVersion);
    if (remVer <= curVer) {
        if (errorOut) errorOut->clear();
        return false; // Up to date
    }

    AvailableUpdate upd;
    upd.version = latestVersion;
    upd.tagName = tagName;
    const QString rawName = data.value(QStringLiteral("name")).toString();
    upd.releaseName = rawName.isEmpty() ? tagName : rawName;
    upd.releaseNotes = localizedReleaseNotes(data.value(QStringLiteral("body")).toString(), language);
    upd.releaseUrl = QStringLiteral("https://github.com/%1/releases/tag/%2")
                         .arg(QString::fromLatin1(kGitHubRepo), tagName);

    const QString expectedAsset = QStringLiteral("Leaflet_Setup_%1.exe").arg(latestVersion);
    const QJsonArray assets = data.value(QStringLiteral("assets")).toArray();
    for (const QJsonValue& v : assets) {
        const QJsonObject item = v.toObject();
        const QString name = item.value(QStringLiteral("name")).toString();
        if (name.compare(expectedAsset, Qt::CaseInsensitive) != 0) continue;
        const QString urlStr = item.value(QStringLiteral("browser_download_url")).toString();
        if (QFileInfo(name).fileName() != name || !installerNameRe().match(name).hasMatch() ||
            !isTrustedGitHubUrl(QUrl(urlStr), true)) {
            if (errorOut) *errorOut = QStringLiteral("릴리스 설치 파일 정보가 안전하지 않습니다.");
            return false;
        }
        const QString digestRaw = item.value(QStringLiteral("digest")).toString();
        const auto dMatch = sha256DigestRe().match(digestRaw);
        upd.hasAsset = true;
        upd.asset.name = name;
        upd.asset.downloadUrl = urlStr;
        upd.asset.size = std::max<qint64>(0, item.value(QStringLiteral("size")).toInteger(0));
        upd.asset.sha256 = dMatch.hasMatch() ? dMatch.captured(1).toLower() : QString();
        break;
    }

    if (out) *out = upd;
    if (errorOut) errorOut->clear();
    return true;
}

QString detectInstallationScope(bool isMsixPackaged) {
    if (isMsixPackaged || !qEnvironmentVariableIsEmpty("LEAFLET_QA_VERSION")) {
        return {};
    }
    const QString exeCanon = canonicalLower(QCoreApplication::applicationFilePath());
    const struct {
        HKEY hive;
        const char* scope;
    } hives[] = {
        {HKEY_CURRENT_USER, "/CURRENTUSER"},
        {HKEY_LOCAL_MACHINE, "/ALLUSERS"},
    };
    for (const auto& entry : hives) {
        const QString loc = readRegistryString(entry.hive, kUninstallSubkey, L"InstallLocation", KEY_WOW64_64KEY);
        if (loc.isEmpty()) continue;
        const QString installedExe = canonicalLower(QDir(loc).filePath(QStringLiteral("Leaflet.exe")));
        if (installedExe == exeCanon) {
            return QString::fromLatin1(entry.scope);
        }
    }
    return {};
}

QString updateRetryMarkerPath() {
    return QDir(localDataRoot()).filePath(QStringLiteral("update-retry"));
}

void cleanStagedInstallerDownloads(const QString& currentVersion) {
    const QVersionNumber curVer = QVersionNumber::fromString(currentVersion);
    const qint64 nowEpoch = QDateTime::currentSecsSinceEpoch();

    // 1. Clean legacy/manual interactive downloads under %TEMP%/sPDF/updates.
    const QDir tempDir(tempUpdatesDir());
    if (tempDir.exists()) {
        for (const QFileInfo& fi : tempDir.entryInfoList(QDir::Files)) {
            QString name = fi.fileName();
            if (name.endsWith(QStringLiteral(".part"), Qt::CaseInsensitive)) {
                name.chop(5);
            }
            if (installerNameRe().match(name).hasMatch()) {
                QFile::remove(fi.absoluteFilePath());
            }
        }
        tempDir.rmdir(QStringLiteral("."));
    }

    // 2. Clean background staging folders under %LOCALAPPDATA%/sPDF/installer-cache/update-*.
    const QDir cacheRoot(installerCacheRoot());
    if (!cacheRoot.exists()) return;
    const QString rootCanon = canonicalLower(cacheRoot.absolutePath());
    for (const QFileInfo& dirInfo : cacheRoot.entryInfoList({QStringLiteral("update-*")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (dirInfo.isSymLink()) continue;
        const QString dirPath = dirInfo.absoluteFilePath();
        if (canonicalLower(QFileInfo(dirPath).absolutePath()) != rootCanon) continue;
        QDir folder(dirPath);
        for (const QFileInfo& fi : folder.entryInfoList({QStringLiteral("Leaflet_Setup_*.exe*")}, QDir::Files)) {
            QString name = fi.fileName();
            if (name.endsWith(QStringLiteral(".part"), Qt::CaseInsensitive)) {
                name.chop(5);
            }
            const auto m = installerNameRe().match(name);
            if (!m.hasMatch()) continue;
            const QVersionNumber fileVer = QVersionNumber::fromString(m.captured(1));
            const qint64 ageSecs = nowEpoch - fi.lastModified().toSecsSinceEpoch();
            if (fileVer <= curVer || ageSecs > kStaleCacheSeconds) {
                QFile::remove(fi.absoluteFilePath());
            }
        }
        const bool hasInstallers = !folder.entryList({QStringLiteral("*.exe*")}, QDir::Files).isEmpty();
        const qint64 folderAge = nowEpoch - dirInfo.lastModified().toSecsSinceEpoch();
        if (!hasInstallers && folderAge > 3600) {
            QFile::remove(folder.filePath(QStringLiteral("install.log")));
            cacheRoot.rmdir(dirInfo.fileName());
        }
    }
}

bool verifyFileSha256(const QString& path, const QString& expectedHex) {
    if (expectedHex.size() != 64) return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&f)) return false;
    const QString actual = QString::fromLatin1(hash.result().toHex()).toLower();
    return actual == expectedHex.toLower();
}

bool launchInteractiveInstaller(const QString& path, const QString& language, QString* errorOut) {
    const QFileInfo fi(path);
    if (!fi.isFile() || !installerNameRe().match(fi.fileName()).hasMatch()) {
        if (errorOut) *errorOut = QStringLiteral("실행할 업데이트 설치 파일이 올바르지 않습니다.");
        return false;
    }
    const QString langArg = (language == QLatin1String("ko")) ? QStringLiteral("korean") : QStringLiteral("english");
    const QStringList args{
        QStringLiteral("/SP-"),
        QStringLiteral("/CLOSEAPPLICATIONS"),
        QStringLiteral("/LANG=%1").arg(langArg),
    };
    if (!QProcess::startDetached(fi.absoluteFilePath(), args, fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("업데이트 설치 파일을 실행하지 못했습니다.");
        return false;
    }
    return true;
}

bool launchBackgroundSilentInstaller(
    const QString& path,
    const AvailableUpdate& update,
    const QString& language,
    const QString& scope,
    bool isMsixPackaged,
    QString* errorOut) {
    const QFileInfo fi(path);
    if (scope.isEmpty() || scope != detectInstallationScope(isMsixPackaged) ||
        !fi.isFile() || fi.fileName() != update.asset.name) {
        if (errorOut) *errorOut = QStringLiteral("설치 환경이 변경되어 자동 설치를 건너뛰었습니다.");
        return false;
    }
    if (!verifyFileSha256(fi.absoluteFilePath(), update.asset.sha256)) {
        if (errorOut) *errorOut = QStringLiteral("설치 파일 SHA-256 검증에 실패했습니다.");
        return false;
    }
    const QString langArg = (language == QLatin1String("ko")) ? QStringLiteral("korean") : QStringLiteral("english");
    const QString logPath = QDir(fi.absolutePath()).filePath(QStringLiteral("install.log"));
    const QStringList args{
        scope,
        QStringLiteral("/VERYSILENT"),
        QStringLiteral("/SUPPRESSMSGBOXES"),
        QStringLiteral("/SP-"),
        QStringLiteral("/NORESTART"),
        QStringLiteral("/NOCLOSEAPPLICATIONS"),
        QStringLiteral("/NORESTARTAPPLICATIONS"),
        QStringLiteral("/LANG=%1").arg(langArg),
        QStringLiteral("/LEAFLETPID=%1").arg(QCoreApplication::applicationPid()),
        QStringLiteral("/LOG=%1").arg(QDir::toNativeSeparators(logPath)),
    };
    if (scope == QLatin1String("/ALLUSERS")) {
        QStringList quoted;
        quoted.reserve(args.size());
        for (const QString& a : args) quoted.append(quoteWindowsArg(a));
        const std::wstring wExe = QDir::toNativeSeparators(fi.absoluteFilePath()).toStdWString();
        const std::wstring wArgs = quoted.join(QLatin1Char(' ')).toStdWString();
        const std::wstring wDir = QDir::toNativeSeparators(fi.absolutePath()).toStdWString();
        const INT_PTR rc = reinterpret_cast<INT_PTR>(
            ShellExecuteW(nullptr, L"runas", wExe.c_str(), wArgs.c_str(), wDir.c_str(), SW_SHOWNORMAL));
        if (rc <= 32) {
            if (errorOut) *errorOut = QStringLiteral("관리자 권한 승인이 취소되었습니다.");
            return false;
        }
        return true;
    }
    if (!QProcess::startDetached(fi.absoluteFilePath(), args, fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("업데이트 설치 파일을 실행하지 못했습니다.");
        return false;
    }
    return true;
}

bool showNativeUpdateDialog(
    QWidget* parent,
    QNetworkAccessManager* network,
    const AvailableUpdate& update,
    const QString& currentVersion,
    const QString& language,
    bool darkTheme,
    bool metered,
    QString* downloadedPathOut) {
    if (!network) return false;
    QDialog dlg(parent);
    dlg.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dlg.setWindowTitle(QStringLiteral("Leaflet 업데이트"));
    dlg.setMinimumSize(680, 540);
    dlg.resize(760, 600);
    applyWindowDarkTitleBar(&dlg, darkTheme);

    auto* layout = new QVBoxLayout(&dlg);
    layout->setContentsMargins(24, 22, 24, 22);
    layout->setSpacing(12);

    auto* title = new QLabel(
        QStringLiteral("<h3>Leaflet %1 업데이트가 있습니다.</h3>").arg(update.version), &dlg);
    title->setWordWrap(true);
    layout->addWidget(title);

    auto* form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setHorizontalSpacing(20);
    form->setVerticalSpacing(8);
    form->addRow(QStringLiteral("현재 버전"), new QLabel(QStringLiteral("v%1").arg(currentVersion), &dlg));
    form->addRow(QStringLiteral("새 버전"), new QLabel(QStringLiteral("v%1").arg(update.version), &dlg));
    auto* assetLabel = new QLabel(
        update.hasAsset
            ? QStringLiteral("%1 (%2)").arg(update.asset.name, sizeText(update.asset.size))
            : QStringLiteral("등록 대기 중"),
        &dlg);
    assetLabel->setWordWrap(true);
    form->addRow(QStringLiteral("설치 파일"), assetLabel);
    layout->addLayout(form);

    layout->addWidget(new QLabel(QStringLiteral("변경 내용"), &dlg));
    auto* notesView = new QTextBrowser(&dlg);
    notesView->setMinimumHeight(220);
    notesView->setOpenExternalLinks(true);
    notesView->document()->setDocumentMargin(14);
    notesView->setMarkdown(
        update.releaseNotes.isEmpty() ? QStringLiteral("변경 기록이 없습니다.") : update.releaseNotes);
    layout->addWidget(notesView, 1);

    if (metered && update.hasAsset) {
        auto* meteredNotice = new QLabel(
            QStringLiteral("데이터 요금제(종량제·테더링) 연결 중입니다. 설치 파일(약 %1) 다운로드 시 데이터가 사용됩니다.")
                .arg(sizeText(update.asset.size)),
            &dlg);
        meteredNotice->setWordWrap(true);
        meteredNotice->setStyleSheet(QStringLiteral("color: #B45309; font-weight: 600; padding: 2px 0;"));
        layout->addWidget(meteredNotice);
    }

    auto* progressBar = new QProgressBar(&dlg);
    progressBar->setTextVisible(false);
    progressBar->setVisible(false);
    layout->addWidget(progressBar);

    auto* statusLabel = new QLabel(&dlg);
    statusLabel->setWordWrap(true);
    layout->addWidget(statusLabel);

    auto* buttons = new QDialogButtonBox(&dlg);
    auto* releaseBtn = new QPushButton(QStringLiteral("릴리스 페이지"), &dlg);
    releaseBtn->setIcon(fluentIcon(QStringLiteral("external")));
    releaseBtn->setMinimumHeight(36);
    releaseBtn->setStyleSheet(QStringLiteral("padding: 6px 14px;"));
    QObject::connect(releaseBtn, &QPushButton::clicked, &dlg, [&]() {
        if (!update.releaseUrl.isEmpty()) {
            QDesktopServices::openUrl(QUrl(update.releaseUrl));
        }
    });
    buttons->addButton(releaseBtn, QDialogButtonBox::HelpRole);

    auto* laterBtn = new QPushButton(QStringLiteral("나중에"), &dlg);
    laterBtn->setIcon(fluentIcon(QStringLiteral("close")));
    laterBtn->setMinimumHeight(36);
    laterBtn->setStyleSheet(QStringLiteral("padding: 6px 14px;"));
    buttons->addButton(laterBtn, QDialogButtonBox::RejectRole);

    auto* installBtn = new QPushButton(QStringLiteral("다운로드 후 설치"), &dlg);
    installBtn->setProperty("accent", true);
    installBtn->setIcon(fluentIcon(QStringLiteral("download"), Qt::white));
    installBtn->setMinimumHeight(36);
    installBtn->setStyleSheet(QStringLiteral("padding: 6px 14px;"));
    buttons->addButton(installBtn, QDialogButtonBox::AcceptRole);
    layout->addWidget(buttons);

    if (!update.hasAsset) {
        installBtn->setEnabled(false);
        statusLabel->setText(QStringLiteral("이 릴리스에는 아직 Windows 설치 파일이 없습니다."));
    } else if (update.asset.sha256.isEmpty()) {
        installBtn->setEnabled(false);
        statusLabel->setText(QStringLiteral("설치 파일 무결성 정보가 없어 앱 안에서는 자동 설치하지 않습니다."));
    }

    QPointer<QNetworkReply> activeReply;
    QFile* partFile = nullptr;
    QString partPath;
    QString destPath;
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    qint64 completedBytes = 0;
    QElapsedTimer timer;
    bool cancelled = false;
    bool writeFailed = false;

    auto cleanupPart = [&]() {
        if (partFile) {
            if (partFile->isOpen()) partFile->close();
            delete partFile;
            partFile = nullptr;
        }
        if (!partPath.isEmpty()) {
            QFile::remove(partPath);
            partPath.clear();
        }
    };

    QObject::connect(laterBtn, &QPushButton::clicked, &dlg, [&]() {
        if (activeReply) {
            cancelled = true;
            statusLabel->setText(QStringLiteral("다운로드를 취소하는 중입니다…"));
            activeReply->abort();
            return;
        }
        dlg.reject();
    });

    QObject::connect(installBtn, &QPushButton::clicked, &dlg, [&]() {
        if (activeReply || !update.hasAsset || update.asset.sha256.isEmpty()) return;
        const QString root = tempUpdatesDir();
        if (!QDir().mkpath(root)) {
            QMessageBox::warning(&dlg, QStringLiteral("업데이트 다운로드 실패"), QStringLiteral("임시 다운로드 폴더를 만들 수 없습니다."));
            return;
        }
        destPath = QDir(root).filePath(update.asset.name);
        partPath = destPath + QStringLiteral(".part");
        QFile::remove(partPath);
        partFile = new QFile(partPath);
        if (!partFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            cleanupPart();
            QMessageBox::warning(&dlg, QStringLiteral("업데이트 다운로드 실패"), QStringLiteral("임시 파일을 열 수 없습니다."));
            return;
        }
        hasher.reset();
        completedBytes = 0;
        cancelled = false;
        writeFailed = false;
        timer.restart();

        installBtn->setEnabled(false);
        releaseBtn->setEnabled(false);
        progressBar->setVisible(true);
        progressBar->setRange(0, 0);
        statusLabel->setText(QStringLiteral("업데이트 설치 파일을 다운로드하는 중입니다…"));

        QNetworkRequest req{QUrl(update.asset.downloadUrl)};
        req.setRawHeader("User-Agent", QByteArray("Leaflet/") + currentVersion.toUtf8());
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        activeReply = network->get(req);

        QObject::connect(activeReply, &QNetworkReply::readyRead, &dlg, [&]() {
            if (!activeReply || !partFile) return;
            const QByteArray chunk = activeReply->readAll();
            if (chunk.isEmpty()) return;
            if (partFile->write(chunk) != chunk.size()) {
                writeFailed = true;
                activeReply->abort();
                return;
            }
            hasher.addData(chunk);
            completedBytes += chunk.size();
            const double elapsedSec = std::max(0.001, static_cast<double>(timer.elapsed()) / 1000.0);
            const double speedMb = (static_cast<double>(completedBytes) / elapsedSec) / (1024.0 * 1024.0);
            const qint64 total = update.asset.size;
            QString pctPrefix;
            if (total > 0) {
                const int pct = std::clamp(static_cast<int>((completedBytes * 100) / total), 0, 100);
                progressBar->setRange(0, 100);
                progressBar->setValue(pct);
                pctPrefix = QStringLiteral("%1% · ").arg(pct);
            }
            statusLabel->setText(
                QStringLiteral("%1%2 / %3 · %4 MB/s")
                    .arg(pctPrefix, sizeText(completedBytes), sizeText(total))
                    .arg(speedMb, 0, 'f', 1));
        });

        QObject::connect(activeReply, &QNetworkReply::finished, &dlg, [&]() {
            if (!activeReply) return;
            const QNetworkReply::NetworkError err = activeReply->error();
            const QString errStr = activeReply->errorString();
            if (partFile && !writeFailed && !cancelled) {
                const QByteArray rem = activeReply->readAll();
                if (!rem.isEmpty()) {
                    if (partFile->write(rem) != rem.size()) {
                        writeFailed = true;
                    } else {
                        hasher.addData(rem);
                        completedBytes += rem.size();
                    }
                }
            }
            activeReply->deleteLater();
            activeReply = nullptr;

            auto resetButtons = [&]() {
                releaseBtn->setEnabled(true);
                installBtn->setEnabled(update.hasAsset && !update.asset.sha256.isEmpty());
            };

            if (cancelled) {
                cleanupPart();
                progressBar->setVisible(false);
                statusLabel->setText(QStringLiteral("업데이트 다운로드를 취소했습니다."));
                resetButtons();
                return;
            }
            if (writeFailed || err != QNetworkReply::NoError) {
                cleanupPart();
                progressBar->setVisible(false);
                const QString msg = writeFailed
                                        ? QStringLiteral("설치 파일을 디스크에 저장할 수 없습니다.")
                                        : QStringLiteral("업데이트 다운로드에 실패했습니다: %1").arg(errStr);
                statusLabel->setText(msg);
                QMessageBox::warning(&dlg, QStringLiteral("업데이트 다운로드 실패"), msg);
                resetButtons();
                return;
            }
            partFile->flush();
            partFile->close();
            delete partFile;
            partFile = nullptr;

            if (update.asset.size > 0 && completedBytes != update.asset.size) {
                QFile::remove(partPath);
                partPath.clear();
                progressBar->setVisible(false);
                const QString msg = QStringLiteral("설치 파일 크기가 다릅니다: %1 / %2 bytes")
                                        .arg(completedBytes)
                                        .arg(update.asset.size);
                statusLabel->setText(msg);
                QMessageBox::warning(&dlg, QStringLiteral("업데이트 검증 실패"), msg);
                resetButtons();
                return;
            }
            const QString actualSha = QString::fromLatin1(hasher.result().toHex()).toLower();
            if (actualSha != update.asset.sha256.toLower()) {
                QFile::remove(partPath);
                partPath.clear();
                progressBar->setVisible(false);
                const QString msg = QStringLiteral("설치 파일 SHA-256 검증에 실패했습니다.");
                statusLabel->setText(msg);
                QMessageBox::warning(&dlg, QStringLiteral("업데이트 검증 실패"), msg);
                resetButtons();
                return;
            }
            if (!atomicMoveReplace(partPath, destPath)) {
                QFile::remove(partPath);
                partPath.clear();
                progressBar->setVisible(false);
                const QString msg = QStringLiteral("검증된 설치 파일을 배치할 수 없습니다.");
                statusLabel->setText(msg);
                QMessageBox::warning(&dlg, QStringLiteral("업데이트 저장 실패"), msg);
                resetButtons();
                return;
            }
            partPath.clear();
            progressBar->setRange(0, 100);
            progressBar->setValue(100);
            statusLabel->setText(QStringLiteral("다운로드와 SHA-256 검증을 마쳤습니다."));
            if (downloadedPathOut) *downloadedPathOut = destPath;
            dlg.accept();
        });
    });

    Q_UNUSED(language);
    const bool accepted = (dlg.exec() == QDialog::Accepted);
    if (activeReply) {
        cancelled = true;
        activeReply->abort();
    }
    cleanupPart();
    return accepted;
}

// --- BackgroundUpdater ------------------------------------------------------

BackgroundUpdater::BackgroundUpdater(QObject* parent) : QObject(parent) {}

BackgroundUpdater::~BackgroundUpdater() {
    cancel();
}

void BackgroundUpdater::cleanupActiveFolder() {
    if (activeFile_) {
        if (activeFile_->isOpen()) activeFile_->close();
        activeFile_->deleteLater();
        activeFile_.clear();
    }
    if (!activePartPath_.isEmpty()) {
        QFile::remove(activePartPath_);
        activePartPath_.clear();
    }
    if (!activeFolder_.isEmpty()) {
        QDir(activeFolder_).removeRecursively();
        activeFolder_.clear();
    }
}

void BackgroundUpdater::cancel() {
    if (activeReply_) {
        QNetworkReply* r = activeReply_.data();
        activeReply_.clear();
        r->abort();
        r->deleteLater();
    }
    busy_ = false;
    cleanupActiveFolder();
}

bool BackgroundUpdater::start(
    QNetworkAccessManager* network,
    const AvailableUpdate& update,
    const QString& currentVersion,
    const QString& language,
    const QString& scope) {
    if (!network || busy_ || scope.isEmpty() || !update.hasAsset || update.asset.sha256.isEmpty()) {
        return false;
    }
    const QVersionNumber curVer = QVersionNumber::fromString(currentVersion);
    const QVersionNumber remVer = QVersionNumber::fromString(update.version);
    if (remVer <= curVer) return false;
    if (hasReady_ && QVersionNumber::fromString(readyUpdate_.version) >= remVer) {
        return true;
    }

    // Write retry marker so an interrupted download or declined UAC retries next launch.
    QDir().mkpath(localDataRoot());
    QFile marker(updateRetryMarkerPath());
    if (marker.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        marker.write(currentVersion.toLatin1());
        marker.close();
    }

    const QString root = installerCacheRoot();
    if (!QDir().mkpath(root)) return false;
    const QString folder = QDir(root).filePath(
        QStringLiteral("update-%1").arg(QUuid::createUuid().toString(QUuid::Id128)));
    if (!QDir().mkpath(folder)) return false;

    const QString destPath = QDir(folder).filePath(update.asset.name);
    const QString partPath = destPath + QStringLiteral(".part");
    auto* file = new QFile(partPath, this);
    if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        delete file;
        QDir(folder).removeRecursively();
        return false;
    }

    busy_ = true;
    activeFolder_ = folder;
    activePartPath_ = partPath;
    activeFile_ = file;

    QNetworkRequest req{QUrl(update.asset.downloadUrl)};
    req.setRawHeader("User-Agent", QByteArray("Leaflet/") + currentVersion.toUtf8());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply* reply = network->get(req);
    activeReply_ = reply;

    auto hasher = std::make_shared<QCryptographicHash>(QCryptographicHash::Sha256);
    auto completed = std::make_shared<qint64>(0);
    auto writeErr = std::make_shared<bool>(false);

    connect(reply, &QNetworkReply::readyRead, this, [this, reply, file, hasher, completed, writeErr]() {
        if (activeFile_.data() != file || *writeErr) return;
        const QByteArray chunk = reply->readAll();
        if (chunk.isEmpty()) return;
        if (file->write(chunk) != chunk.size()) {
            *writeErr = true;
            reply->abort();
            return;
        }
        hasher->addData(chunk);
        *completed += chunk.size();
    });

    connect(reply, &QNetworkReply::finished, this,
            [this, reply, file, hasher, completed, writeErr, destPath, partPath, folder, update, language, scope]() {
                const bool stale = (activeReply_.data() != reply);
                if (!stale) activeReply_.clear();
                const auto err = reply->error();
                if (!*writeErr && err == QNetworkReply::NoError) {
                    const QByteArray rem = reply->readAll();
                    if (!rem.isEmpty()) {
                        if (file->write(rem) != rem.size()) {
                            *writeErr = true;
                        } else {
                            hasher->addData(rem);
                            *completed += rem.size();
                        }
                    }
                }
                file->flush();
                file->close();
                file->deleteLater();
                reply->deleteLater();

                if (stale) {
                    if (activeFile_.data() == file) activeFile_.clear();
                    QFile::remove(partPath);
                    QDir(folder).removeRecursively();
                    return;
                }
                busy_ = false;
                if (activeFile_.data() == file) activeFile_.clear();
                const QString actualSha = QString::fromLatin1(hasher->result().toHex()).toLower();
                const bool sizeOk = (update.asset.size <= 0 || *completed == update.asset.size);
                const bool ok = !*writeErr && err == QNetworkReply::NoError && sizeOk &&
                                actualSha == update.asset.sha256.toLower() &&
                                atomicMoveReplace(partPath, destPath);
                activeFolder_.clear();
                activePartPath_.clear();
                if (!ok) {
                    QFile::remove(partPath);
                    QDir(folder).removeRecursively();
                    return;
                }
                if (hasReady_ && !readyFolder_.isEmpty()) {
                    QDir(readyFolder_).removeRecursively();
                }
                hasReady_ = true;
                readyPath_ = destPath;
                readyFolder_ = folder;
                readyUpdate_ = update;
                readyLanguage_ = language;
                readyScope_ = scope;
            });
    return true;
}

bool BackgroundUpdater::installOnClose(bool isMsixPackaged, QString* errorOut) {
    if (!hasReady_ || busy_) return false;
    if (!launchBackgroundSilentInstaller(
            readyPath_, readyUpdate_, readyLanguage_, readyScope_, isMsixPackaged, errorOut)) {
        return false;
    }
    hasReady_ = false;
    readyPath_.clear();
    readyFolder_.clear();
    return true;
}
