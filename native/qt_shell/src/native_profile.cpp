#include "native_profile.h"
#include "i18n.h"
#include <QClipboard>
#include <QComboBox>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSizePolicy>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <limits>
#include <psapi.h>
#include <tlhelp32.h>

namespace NativeProfile {
namespace {
struct Row {
    QString module, name, lane, key;
    qint64 id = 0, parent = 0, start = 0, elapsed = 0, self = 0, cpu = 0;
    bool moduleRoot = true;
    bool counted = false;
};

QString moduleFor(const QString& name) {
    if (name.startsWith("PdfBridge")) return "Parser";
    if (name.startsWith("DX12::import") || name.startsWith("DX12::create")) return "GPU Upload";
    if (name.startsWith("DX12::request") || name.contains("SharpSignaled")) return trKo("GPU Worker · 요청/완료");
    if (name.startsWith("DX12") || name.endsWith("paintEvent")) return "Present";
    if (name.contains("Task::")) return "CPU Worker";
    return "CPU Orchestrator";
}

struct Stat {
    qint64 calls = 0, total = 0, self = 0, cpu = 0;
    qint64 minimum = std::numeric_limits<qint64>::max(), maximum = 0;
    void add(const Row& r) {
        minimum = qMin(minimum, r.elapsed);
        maximum = qMax(maximum, r.elapsed);
        ++calls;
        total += r.elapsed;
        self += r.self;
        cpu += r.cpu;
    }
    void addNested(const Row& r) {
        self += r.self;
        cpu += r.cpu;
    }
};

using Stats = QMap<QString, Stat>;

constexpr int kSortRole = Qt::UserRole + 1;

struct SortableItem : public QTreeWidgetItem {
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem& other) const override {
        const int col = treeWidget() ? treeWidget()->sortColumn() : 0;
        const QVariant a = data(col, kSortRole);
        const QVariant b = other.data(col, kSortRole);
        if (a.isValid() && b.isValid()) {
            return a.toLongLong() < b.toLongLong();
        }
        return text(col).compare(other.text(col), Qt::CaseInsensitive) < 0;
    }
};

QString ms(qint64 us) { return QString::number(us / 1000., 'f', 3); }

QString memory(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    PROCESS_MEMORY_COUNTERS_EX c{};
    if (!h) return "—";
    bool ok = GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof(c));
    CloseHandle(h);
    if (!ok) return "—";
    return QString("%1 / %2 MB").arg(c.WorkingSetSize / 1048576).arg(c.PrivateUsage / 1048576);
}

QString workers(DWORD pid) {
    auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return "—";
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    QStringList list;
    if (Process32FirstW(snapshot, &e)) do {
        if (e.th32ParentProcessID == pid && e.th32ProcessID != GetCurrentProcessId())
            list << QString::fromWCharArray(e.szExeFile) + " " + memory(e.th32ProcessID);
    } while (Process32NextW(snapshot, &e));
    CloseHandle(snapshot);
    return list.isEmpty() ? trKo("없음") : list.join("   ");
}

struct View {
    QTreeWidget *tree = nullptr, *functions = nullptr, *time = nullptr;
    QStackedWidget* stack = nullptr;

    QStackedWidget* create() {
        stack = new QStackedWidget;
        tree = new QTreeWidget;
        functions = new QTreeWidget;
        time = new QTreeWidget;
        stack->addWidget(tree);
        stack->addWidget(functions);
        stack->addWidget(time);
        functions->setHeaderLabels({trKo("함수"), trKo("호출"), trKo("전체(ms)"), trKo("평균(ms)"), trKo("최소(ms)"), trKo("최대(ms)")});
        functions->setRootIsDecorated(false);
        tree->setHeaderLabels({trKo("모듈 / 함수"), trKo("호출"), trKo("총 시간 (ms)"), trKo("자체 시간 (ms)"), trKo("CPU 시간 (ms)"), trKo("비중")});
        time->setHeaderLabels({trKo("레인"), trKo("이벤트"), trKo("시작 (ms)"), trKo("소요 시간 (ms)"), trKo("자체 CPU (ms)"), trKo("자체 Wall (ms)"), trKo("타임라인")});
        for (auto* t : {tree, functions, time}) {
            t->setAlternatingRowColors(true);
            t->setUniformRowHeights(true);
            t->header()->setStretchLastSection(false);
            t->header()->setSectionResizeMode(QHeaderView::Interactive);
            t->header()->setSectionsClickable(true);
            t->header()->setSortIndicatorShown(true);
            t->setSortingEnabled(true);
        }
        tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        const int treeWidths[] = {68, 96, 96, 96, 68};
        for (int i = 0; i < 5; ++i) tree->setColumnWidth(i + 1, treeWidths[i]);
        tree->sortByColumn(3, Qt::DescendingOrder);

        functions->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        const int fnWidths[] = {68, 96, 96, 96, 96};
        for (int i = 0; i < 5; ++i) functions->setColumnWidth(i + 1, fnWidths[i]);
        functions->sortByColumn(2, Qt::DescendingOrder);

        const int timeWidths[] = {125, 220, 88, 92, 92, 92};
        for (int i = 0; i < 6; ++i) time->setColumnWidth(i, timeWidths[i]);
        time->header()->setSectionResizeMode(6, QHeaderView::Stretch);
        time->setRootIsDecorated(false);
        time->sortByColumn(2, Qt::AscendingOrder);
        return stack;
    }

    void renderTree(const Stats& stats) {
        const int sortCol = tree->sortColumn();
        const Qt::SortOrder sortOrder = tree->header()->sortIndicatorOrder();
        const int scrollPos = tree->verticalScrollBar() ? tree->verticalScrollBar()->value() : 0;
        QString selectedKey;
        if (auto* cur = tree->currentItem()) {
            selectedKey = cur->data(0, Qt::UserRole).toString();
        }
        QMap<QString, bool> expanded;
        for (QTreeWidgetItemIterator it(tree); *it; ++it)
            expanded[(*it)->data(0, Qt::UserRole).toString()] = (*it)->isExpanded();

        tree->setUpdatesEnabled(false);
        tree->setSortingEnabled(false);
        tree->clear();
        qint64 total = 0;
        for (auto it = stats.cbegin(); it != stats.cend(); ++it)
            if (!it.key().contains('\t')) total += it->self;

        QMap<QString, QTreeWidgetItem*> nodes;
        QTreeWidgetItem* restoreCurrent = nullptr;
        for (auto it = stats.cbegin(); it != stats.cend(); ++it) {
            const auto& key = it.key();
            const int sep = key.lastIndexOf('\t');
            QTreeWidgetItem* parentItem = nullptr;
            if (sep >= 0) {
                QString parentKey = key.left(sep);
                while (!parentKey.isEmpty()) {
                    auto found = nodes.find(parentKey);
                    if (found != nodes.end()) {
                        parentItem = found.value();
                        break;
                    }
                    const int nextSep = parentKey.lastIndexOf('\t');
                    parentKey = (nextSep >= 0) ? parentKey.left(nextSep) : QString();
                }
            }
            auto* item = parentItem ? new SortableItem(parentItem) : new SortableItem(tree);
            nodes[key] = item;
            item->setData(0, Qt::UserRole, key);
            const auto& s = it.value();
            const QStringList cells{
                key.mid(sep + 1),
                QString::number(s.calls),
                ms(s.total),
                ms(s.self),
                ms(s.cpu),
                QString::number(100. * s.self / qMax<qint64>(1, total), 'f', 1) + "%"};
            for (int i = 0; i < cells.size(); ++i) item->setText(i, cells[i]);
            item->setData(1, kSortRole, s.calls);
            item->setData(2, kSortRole, s.total);
            item->setData(3, kSortRole, s.self);
            item->setData(4, kSortRole, s.cpu);
            item->setData(5, kSortRole, s.self);
            item->setExpanded(expanded.value(key, true));
            if (!selectedKey.isEmpty() && key == selectedKey) restoreCurrent = item;
        }
        tree->setSortingEnabled(true);
        if (sortCol >= 0) tree->sortItems(sortCol, sortOrder);
        if (restoreCurrent) tree->setCurrentItem(restoreCurrent);
        if (tree->verticalScrollBar()) tree->verticalScrollBar()->setValue(scrollPos);
        tree->setUpdatesEnabled(true);
    }

    void renderFunctions(const Stats& flat) {
        const int sortCol = functions->sortColumn();
        const Qt::SortOrder sortOrder = functions->header()->sortIndicatorOrder();
        const int scrollPos = functions->verticalScrollBar() ? functions->verticalScrollBar()->value() : 0;
        QString selectedName;
        if (auto* cur = functions->currentItem()) selectedName = cur->text(0);

        functions->setUpdatesEnabled(false);
        functions->setSortingEnabled(false);
        functions->clear();
        QTreeWidgetItem* restoreCurrent = nullptr;
        for (auto it = flat.cbegin(); it != flat.cend(); ++it) {
            const auto& v = it.value();
            const qint64 avgUs = (v.calls > 0) ? (v.total / v.calls) : 0;
            const qint64 minUs = (v.calls > 0) ? v.minimum : 0;
            auto* item = new SortableItem(
                functions,
                {it.key(), QString::number(v.calls), ms(v.total),
                 ms(avgUs), ms(minUs), ms(v.maximum)});
            item->setData(1, kSortRole, v.calls);
            item->setData(2, kSortRole, v.total);
            item->setData(3, kSortRole, avgUs);
            item->setData(4, kSortRole, minUs);
            item->setData(5, kSortRole, v.maximum);
            if (!selectedName.isEmpty() && it.key() == selectedName) restoreCurrent = item;
        }
        functions->setSortingEnabled(true);
        if (sortCol >= 0) functions->sortItems(sortCol, sortOrder);
        if (restoreCurrent) functions->setCurrentItem(restoreCurrent);
        if (functions->verticalScrollBar()) functions->verticalScrollBar()->setValue(scrollPos);
        functions->setUpdatesEnabled(true);
    }

    void renderTime(const QVector<Row>& events, qint64 origin) {
        const int sortCol = time->sortColumn();
        const Qt::SortOrder sortOrder = time->header()->sortIndicatorOrder();
        const int scrollPos = time->verticalScrollBar() ? time->verticalScrollBar()->value() : 0;
        time->setUpdatesEnabled(false);
        time->setSortingEnabled(false);
        time->clear();
        if (!events.isEmpty()) {
            QVector<Row> sorted = events;
            std::stable_sort(sorted.begin(), sorted.end(), [](const Row& a, const Row& b) {
                return (a.start != b.start) ? (a.start < b.start) : (a.id < b.id);
            });
            qint64 first = sorted.first().start;
            qint64 last = sorted.first().start + sorted.first().elapsed;
            for (const auto& r : sorted) {
                first = qMin(first, r.start);
                last = qMax(last, r.start + r.elapsed);
            }
            const qint64 span = qMax<qint64>(1, last - first);
            const int barW = qMax(80, time->columnWidth(6) - 10);
            for (const auto& r : sorted) {
                const qint64 relStart = qMax<qint64>(0, r.start - origin);
                auto* item = new SortableItem(
                    time,
                    {r.lane, r.name, ms(relStart),
                     ms(r.elapsed), ms(r.cpu), ms(r.self)});
                item->setData(2, kSortRole, relStart);
                item->setData(3, kSortRole, r.elapsed);
                item->setData(4, kSortRole, r.cpu);
                item->setData(5, kSortRole, r.self);
                item->setData(6, kSortRole, r.elapsed);
                QPixmap bar(barW, 12);
                bar.fill(Qt::transparent);
                QPainter paint(&bar);
                const int maxX = qMax(0, barW - 2);
                const int x = std::clamp(int((r.start - first) * barW / span), 0, maxX);
                const int w = std::clamp(int(r.elapsed * barW / span), 2, qMax(2, barW - x));
                paint.fillRect(x, 2, w, 8, r.elapsed >= 16000 ? QColor("#d97706") : QColor("#397bd4"));
                paint.end();
                item->setData(6, Qt::DecorationRole, bar);
            }
        }
        time->setSortingEnabled(true);
        if (sortCol >= 0) time->sortItems(sortCol, sortOrder);
        if (time->verticalScrollBar()) time->verticalScrollBar()->setValue(scrollPos);
        time->setUpdatesEnabled(true);
    }

    void renderActive(int mode, const Stats& stats, const Stats& flat,
                      const QVector<Row>& events, qint64 origin) {
        if (mode == 0) renderTree(stats);
        else if (mode == 1) renderFunctions(flat);
        else renderTime(events, origin);
    }

    void clearAll() {
        renderTree({});
        renderFunctions({});
        renderTime({}, 0);
    }

    QString copy() const {
        QStringList lines;
        auto* widget = static_cast<QTreeWidget*>(stack->currentWidget());
        auto row = [&](QTreeWidgetItem* item) {
            QStringList columns;
            for (int i = 0; i < widget->columnCount(); ++i) columns << item->text(i);
            lines << columns.join('\t');
        };
        row(widget->headerItem());
        for (QTreeWidgetItemIterator it(widget); *it; ++it) row(*it);
        return lines.join('\n');
    }
};

void send(const char* cmd) {
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), cmd, DWORD(strlen(cmd)), &written, nullptr);
}
} // namespace

int inspect(QApplication& app, const QString& pid) {
    const DWORD parent = pid.toUInt();
    if (!parent) return 2;
    QWidget panel;
    panel.resize(840, 520);
    panel.setMinimumSize(620, 380);
    panel.setWindowTitle(trKo("Leaflet · 함수 검사기"));
    auto* box = new QVBoxLayout(&panel);
    box->setContentsMargins(10, 8, 10, 8);
    box->setSpacing(6);
    auto* controls = new QHBoxLayout;
    auto* pause = new QPushButton(trKo("일시 정지"));
    auto* reset = new QPushButton(trKo("초기화"));
    auto* copy = new QPushButton(trKo("표 복사"));
    for (auto* b : {pause, reset, copy}) controls->addWidget(b);
    auto* display = new QComboBox;
    display->addItems({trKo("모듈별"), trKo("함수별"), trKo("타임라인")});
    display->setAccessibleName(trKo("검사기 표시 방식"));
    controls->addWidget(display);
    controls->addStretch();
    box->addLayout(controls);
    auto* mem = new QLabel;
    auto* worker = new QLabel;
    auto* status = new QLabel;
    auto* hint = new QLabel(trKo("비중은 자체 경과 시간 기준입니다. GPU 요청과 완료는 호스트 측 측정값입니다. 누적 타임라인은 최근 500건을 표시합니다."));
    for (auto* label : {mem, worker, status, hint}) {
        label->setWordWrap(true);
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        box->addWidget(label);
    }
    auto* tabs = new QTabWidget;
    View live, all;
    tabs->addTab(live.create(), trKo("실시간 (1초)"));
    tabs->addTab(all.create(), trKo("실행 중 누적"));
    box->addWidget(tabs);
    for (auto* stack : {live.stack, all.stack})
        QObject::connect(display, &QComboBox::currentIndexChanged, stack, &QStackedWidget::setCurrentIndex);

    QMap<qint64, QString> paths;
    QVector<qint64> pathOrder;
    Stats totals, flat, lastRecent, lastRecentFlat;
    QVector<Row> events, lastWindow;
    qint64 video = -1;
    qint64 origin = 0, dropped = 0, count = 0;
    bool paused = false;
    bool allDirty = true;
    bool liveWasEmpty = true;

    auto renderVisible = [&](bool force) {
        const int mode = display->currentIndex();
        if (tabs->currentIndex() == 0) {
            if (!force && liveWasEmpty && lastWindow.isEmpty()) return;
            liveWasEmpty = lastWindow.isEmpty();
            live.renderActive(mode, lastRecent, lastRecentFlat, lastWindow, origin);
        } else {
            if (!force && !allDirty) return;
            allDirty = false;
            all.renderActive(mode, totals, flat, events, origin);
        }
    };

    QObject::connect(tabs, &QTabWidget::currentChanged, &panel, [&](int) {
        renderVisible(true);
    });
    QObject::connect(display, &QComboBox::currentIndexChanged, &panel, [&](int) {
        renderVisible(true);
    });
    QObject::connect(pause, &QPushButton::clicked, &panel, [&] {
        paused = !paused;
        send(paused ? "pause\n" : "resume\n");
        pause->setText(paused ? trKo("계속 기록") : trKo("일시 정지"));
    });
    QObject::connect(reset, &QPushButton::clicked, &panel, [&] {
        send("reset\n");
        totals.clear();
        flat.clear();
        lastRecent.clear();
        lastRecentFlat.clear();
        paths.clear();
        pathOrder.clear();
        events.clear();
        lastWindow.clear();
        origin = count = dropped = 0;
        allDirty = true;
        liveWasEmpty = true;
        live.clearAll();
        all.clearAll();
        status->clear();
    });
    QObject::connect(copy, &QPushButton::clicked, &panel, [&] {
        renderVisible(true);
        app.clipboard()->setText((tabs->currentIndex() ? all : live).copy());
    });

    QByteArray input;
    QTimer read, refresh;
    QObject::connect(&read, &QTimer::timeout, &panel, [&] {
        HANDLE pipe = GetStdHandle(STD_INPUT_HANDLE);
        DWORD avail = 0, n = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) { app.quit(); return; }
        if (!avail) return;
        QByteArray block(int(qMin<DWORD>(avail, 1048576)), Qt::Uninitialized);
        if (!ReadFile(pipe, block.data(), DWORD(block.size()), &n, nullptr)) { app.quit(); return; }
        input.append(block.constData(), n);
        qsizetype end;
        while ((end = input.indexOf('\n')) >= 0) {
            auto data = QJsonDocument::fromJson(input.left(end)).array();
            input.remove(0, end + 1);
            if (paused || data.size() < 4) continue;
            auto gui = data.at(1).toInteger();
            dropped = data.at(2).toInteger();
            video = data.at(3).toInteger();
            for (int i = 4; i < data.size(); ++i) {
                auto a = data.at(i).toArray();
                if (a.size() != 8 && a.size() != 9) continue;
                auto name = a.at(0).toString();
                auto tid = a.at(7).toInteger();
                QString overrideMod = (a.size() == 9) ? a.at(8).toString() : QString();
                QString mod = overrideMod.isEmpty() ? moduleFor(name) : overrideMod;
                QString lane = overrideMod.isEmpty()
                                   ? (tid == gui ? "UI" : "CPU " + QString::number(tid))
                                   : overrideMod;
                Row r;
                r.module = mod;
                r.name = name;
                r.lane = lane;
                r.id = a.at(1).toInteger();
                r.parent = a.at(2).toInteger();
                r.start = a.at(3).toInteger();
                r.elapsed = a.at(4).toInteger();
                r.self = a.at(5).toInteger();
                r.cpu = a.at(6).toInteger();
                if (!origin || origin > r.start) origin = r.start;
                events.append(r);
                ++count;
                allDirty = true;
            }
        }
    });

    QObject::connect(&refresh, &QTimer::timeout, &panel, [&] {
        mem->setText(trKo("메모리 (작업 집합 / 전용)    Leaflet  ") + memory(parent) +
                     trKo("    검사기  ") + memory(GetCurrentProcessId()) +
                     trKo("    GPU 메모리  ") + (video < 0 ? QString("—") : QString::number(video / 1048576) + " MiB"));
        worker->setText(trKo("워커    ") + workers(parent));
        if (paused) return;

        Stats recent, recentFlat;
        QVector<Row> window;
        std::sort(events.begin(), events.end(), [](const Row& a, const Row& b) { return a.id < b.id; });
        const auto cutoff = now() - 1000000;
        for (auto& r : events) {
            if (!r.counted) {
                const QString parentPath = r.parent ? paths.value(r.parent) : QString();
                const bool sameModule = !parentPath.isEmpty() && parentPath.startsWith(r.module + "\t");
                r.moduleRoot = !sameModule;
                r.key = (sameModule ? parentPath : r.module) + "\t" + r.name;
                if (r.id > 0) {
                    if (!paths.contains(r.id)) {
                        pathOrder.append(r.id);
                    }
                    paths[r.id] = r.key;
                    while (pathOrder.size() > 4096) {
                        paths.remove(pathOrder.takeFirst());
                    }
                }
                r.counted = true;
                flat[r.name].add(r);
                if (r.moduleRoot) totals[r.module].add(r);
                else totals[r.module].addNested(r);
                totals[r.key].add(r);
            }
            if (r.start + r.elapsed >= cutoff) {
                recentFlat[r.name].add(r);
                if (r.moduleRoot) recent[r.module].add(r);
                else recent[r.module].addNested(r);
                recent[r.key].add(r);
                window.append(r);
            }
        }
        while (events.size() > 500) {
            events.removeFirst();
        }
        if (window.size() > 500) {
            window = window.sliced(window.size() - 500);
        }
        lastRecent = std::move(recent);
        lastRecentFlat = std::move(recentFlat);
        lastWindow = std::move(window);

        renderVisible(false);
        status->setText(trKo("기록 %1건    누락 %2건").arg(count).arg(dropped));
        panel.setWindowTitle(trKo("Leaflet · 함수 검사기 (%1)").arg(count));
    });

    read.start(80);
    refresh.start(1000);
    panel.show();
    return app.exec();
}
} // namespace NativeProfile
