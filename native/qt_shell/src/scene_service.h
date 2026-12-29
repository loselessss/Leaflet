#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QProcess>
#include <QRectF>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>

class SceneService : public QObject {
    Q_OBJECT
public:
    explicit SceneService(QObject* parent = nullptr);
    ~SceneService() override;

    bool isAvailable() const { return !workerExe_.isEmpty(); }
    QString unavailableReason() const { return unavailableReason_; }

    void requestScene(
        int generation, const QString& pdfPath, int pageIndex, double scale,
        bool foreground, const QRectF& viewport = QRectF(), bool cmyk = false);
    void setDiskCache(const QString& dbPath, qint64 limitBytes);
    void setPowerSaver(bool enabled);
    bool powerSaver() const { return powerSaver_; }
    void cancelGeneration(int generation);
    void cancelAll();
    void stopWorkers();

signals:
    void sceneReady(
        int generation, int pageIndex, double scale, const QRectF& viewport,
        bool hasImageDownsample, const QByteArray& lfscBytes, quint32 commands);
    void sceneFailed(int generation, int pageIndex, double scale, const QString& reason);

private slots:
    void pollRequests();
    void onPipeReadyRead();

private:
    struct PendingJob {
        QString id;
        quint64 seq = 0;
        int generation = 0;
        int pageIndex = 0;
        double scale = 1.0;
        QRectF viewport;
        QString resultPath;
        qint64 submitUs = 0;
    };

    bool ensureWorkerRunning();
    bool ensurePipeWorkerRunning();
    void applyWorkerPowerMode();
    void applyWorkerPowerModeTo(QProcess* proc);
    void submitPipeRequest(
        int generation, const QString& pdfPath, int pageIndex, double clampedScale,
        bool foreground, const QRectF& viewport, const QString& password);
    void sendPipeCancel(quint64 seq);
    bool parseResultFile(
        const QString& path, QByteArray& outLfsc, quint32& outCommands,
        bool& outHasImageDownsample, QString& outError) const;
    bool parseResultBlob(
        const QByteArray& blob, QByteArray& outLfsc, quint32& outCommands,
        bool& outHasImageDownsample, QString& outError) const;

    SceneService* inkService_ = nullptr;
    bool ink_ = false;
    bool powerSaver_ = false;
    QString workerExe_;
    QString unavailableReason_;
    QTemporaryDir serviceDir_;
    QString cacheDbPath_;
    qint64 cacheLimitBytes_ = 0;
    QProcess* process_ = nullptr;
    QProcess* pipeProcess_ = nullptr;
    QByteArray pipeReadBuf_;
    QTimer* pollTimer_ = nullptr;
    QHash<QString, PendingJob> pending_;
    QHash<quint64, PendingJob> pipePending_;
    quint64 nextSeq_ = 1;
};
