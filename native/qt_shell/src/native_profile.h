#pragma once
#include <QApplication>
#include <QProcess>
#include <QTimer>
#include <QJsonDocument>
#include <QJsonArray>
#include <QMutex>
#include <QSet>
#include <atomic>
#include <chrono>
#include <functional>
#include <windows.h>

namespace NativeProfile {
using Clock = std::chrono::steady_clock;
inline qint64 now() {
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
}
inline qint64 cpu() {
    FILETIME a,b,k,u;
    if (!GetThreadTimes(GetCurrentThread(),&a,&b,&k,&u)) return 0;
    return ((qint64(k.dwHighDateTime)+u.dwHighDateTime)*4294967296LL+k.dwLowDateTime+u.dwLowDateTime)/10;
}
struct Event {
    QString name;
    QString module;
    qint64 id, parent, start, elapsed, self, ownCpu, tid;
};
inline std::atomic<bool> running{false};
inline std::atomic<unsigned> epoch{0};
inline std::atomic<qint64> sequence{0};
inline QMutex lock;
inline QVector<Event> pending;
inline qint64 lost=0;
inline int scopeCount() {
    QMutexLocker guard(&lock);
    QSet<QByteArray> names;
    for (const auto& e:pending) names.insert(e.name.toUtf8());
    return int(names.size());
}
inline void recordWorker(const QString& workerModule, const QString& label,
                         qint64 startUs, qint64 elapsedUs, qint64 cpuUs) {
    if (!running.load(std::memory_order_relaxed)) return;
    const qint64 clampedElapsed = qMax<qint64>(1, elapsedUs);
    Event ev{label, workerModule, ++sequence, 0, startUs, clampedElapsed,
             clampedElapsed, qMax<qint64>(0, cpuUs), 0};
    QMutexLocker guard(&lock);
    if (!running.load(std::memory_order_relaxed)) return;
    if (pending.size() < 8192) pending.append(std::move(ev)); else ++lost;
}
class Scope {
    static inline thread_local Scope* current=nullptr;
    Scope* outer=nullptr;
    Event event{};
    unsigned generation=0;
    qint64 nested=0, nestedCpu=0, startCpu=0;
public:
    explicit Scope(const char* name) {
        if (!running.load(std::memory_order_relaxed)) return;
        generation=epoch.load();
        outer=current;
        current=this;
        startCpu=cpu();
        event={QString::fromUtf8(name),QString(),++sequence,outer?outer->event.id:0,now(),0,0,0,qint64(GetCurrentThreadId())};
    }
    Scope(const Scope&)=delete;
    ~Scope() {
        if (!event.id) return;
        current=outer;
        event.elapsed=now()-event.start;
        auto used=cpu()-startCpu;
        if (outer) {outer->nested+=event.elapsed; outer->nestedCpu+=used;}
        event.self=qMax<qint64>(0,event.elapsed-nested);
        event.ownCpu=qMax<qint64>(0,used-nestedCpu);
        QMutexLocker guard(&lock);
        if (generation!=epoch || !running) return;
        if (pending.size()<8192) pending.append(std::move(event)); else ++lost;
    }
};

inline void launch(QObject* owner, std::function<qint64()> videoUsage) {
    auto* child=new QProcess(owner);
    auto* timer=new QTimer(child);
    auto stop=[timer] {
        timer->stop();
        running=false;
        QMutexLocker guard(&lock);
        ++epoch;
        pending.clear();
    };
    QObject::connect(child,&QProcess::finished,owner,stop);
    QObject::connect(child,&QProcess::errorOccurred,owner,stop);
    QObject::connect(child,&QProcess::readyReadStandardOutput,child,[child] {
        while (child->canReadLine()) {
            const auto cmd=child->readLine().trimmed();
            QMutexLocker guard(&lock);
            if (cmd=="reset") {pending.clear();lost=0;}
            else if (cmd=="pause" || cmd=="resume") running=cmd=="resume";
            else continue;
            ++epoch;
        }
    });
    QObject::connect(timer,&QTimer::timeout,child,[child,videoUsage] {
        if (child->state()!=QProcess::Running || child->bytesToWrite()) return;
        QVector<Event> batch;
        qint64 dropped;
        {
            QMutexLocker guard(&lock);
            batch.swap(pending);
            dropped=lost;
        }
        QJsonArray rows{now(),qint64(GetCurrentThreadId()),dropped,videoUsage()};
        for (const auto& e:batch) {
            if (e.module.isEmpty())
                rows.append(QJsonArray{e.name,e.id,e.parent,e.start,e.elapsed,e.self,e.ownCpu,e.tid});
            else
                rows.append(QJsonArray{e.name,e.id,e.parent,e.start,e.elapsed,e.self,e.ownCpu,e.tid,e.module});
        }
        child->write(QJsonDocument(rows).toJson(QJsonDocument::Compact)+'\n');
    });
    running=true;
    child->start(QCoreApplication::applicationFilePath(),
        {"--profile-inspector",QString::number(QCoreApplication::applicationPid())});
    timer->start(500);
    QObject::connect(qApp,&QApplication::aboutToQuit,child,[child,stop] {
        stop();
        child->closeWriteChannel();
    });
}
int inspect(QApplication& app, const QString& pid);
}
