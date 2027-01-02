#pragma once

#include "pdf_bridge.h"

#include <QImage>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

int runRasterWorker(int argc, char* argv[]);

class RasterWorkerPool {
public:
    static RasterWorkerPool& instance();

    int workerCount() const { return workerCount_; }
    void setPowerSaver(bool enabled);
    bool powerSaver() const { return powerSaver_.load(std::memory_order_relaxed); }

    void enqueueRenderBgra(
        int priority,
        QString label,
        QString pdfPath,
        int pageIndex,
        float scale,
        int maxDim,
        bool proofCmyk,
        std::function<bool()> isCancelled,
        std::function<void(QImage)> onDone);

    void enqueueRenderClipBgra(
        int priority,
        QString label,
        QString pdfPath,
        int pageIndex,
        float scale,
        const QRectF& pageClip,
        int maxDim,
        bool proofCmyk,
        std::function<bool()> isCancelled,
        std::function<void(PdfClipRender)> onDone);

    void enqueueRenderBgraBanded(
        int priority,
        QString label,
        QString pdfPath,
        int pageIndex,
        QSizeF pageSize,
        float scale,
        int maxDim,
        bool proofCmyk,
        std::function<bool()> isCancelled,
        std::function<void(QImage)> onDone);

    void enqueueRenderClipBgraBanded(
        int priority,
        QString label,
        QString pdfPath,
        int pageIndex,
        QSizeF pageSize,
        float scale,
        const QRectF& pageClip,
        int maxDim,
        bool proofCmyk,
        std::function<bool()> isCancelled,
        std::function<void(PdfClipRender)> onDone);

    void enqueueRenderHomePreview(
        int priority,
        QString label,
        QString pdfPath,
        float scale,
        int maxDim,
        std::function<bool()> isCancelled,
        std::function<void(QImage)> onDone);

    void shutdown();

private:
    RasterWorkerPool();
    ~RasterWorkerPool();

    struct Job {
        int priority = 0;
        quint64 seq = 0;
        int preferredWorker = -1;
        quint32 kind = 0; // 0=renderBgra, 1=renderClipBgra, 2=renderOverprintBgra, 3=homePreview
        QString label;
        QString pdfPath;
        int pageIndex = 0;
        float scale = 1.0f;
        QRectF pageClip;
        int maxDim = 2048;
        bool proofCmyk = false;
        std::function<bool()> isCancelled;
        std::function<void(QImage)> onBgraDone;
        std::function<void(PdfClipRender)> onClipDone;
    };

    struct WorkerHandle {
        void* process = nullptr;
        void* stdinWrite = nullptr;
        void* stdoutRead = nullptr;
    };

    int pickJobIndexLocked(int workerIdx) const;
    void ensureStarted();
    void enqueue(Job job);
    void workerLoop(int workerIdx);
    bool startProcess(WorkerHandle& h, int workerIdx = -1);
    void stopProcess(WorkerHandle& h, bool waitGraceful, int workerIdx = -1);
    bool executeJobOnProcess(WorkerHandle& h, const Job& job, int workerIdx,
                             QImage& outImage, QRectF& outActualClip,
                             qint64& outWallUs, qint64& outCpuUs, bool& outOk);

    int workerCount_ = 2;
    std::atomic<bool> powerSaver_{false};
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Job> queue_;
    quint64 nextSeq_ = 1;
    int nextWorkerTurn_ = 0;
    bool started_ = false;
    bool stopping_ = false;
    std::vector<bool> workerBusy_;
    std::vector<WorkerHandle> handles_;
    std::vector<void*> activeProcs_;
    std::vector<std::thread> threads_;
};
