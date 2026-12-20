#include "native_profile.h"
#include <QClipboard>
#include <QPainter>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QStackedWidget>
#include <QComboBox>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <psapi.h>
#include <tlhelp32.h>
#include <algorithm>

namespace NativeProfile {
namespace {
struct Row {
    QString module, name, lane;
    qint64 id, parent, start, elapsed, self, cpu;
    bool counted=false;
};
QString moduleFor(const QString& name) {
    if (name.startsWith("PdfBridge")) return "Parser";
    if (name.startsWith("DX12::import") || name.startsWith("DX12::create")) return "GPU Upload";
    if (name.startsWith("DX12::request") || name.contains("SharpSignaled")) return "GPU Worker · 요청/완료";
    if (name.startsWith("DX12") || name.endsWith("paintEvent")) return "Present";
    if (name.contains("Task::")) return "CPU Worker";
    return "CPU Orchestrator";
}
struct Stat {
    qint64 calls=0, total=0, self=0, cpu=0;
    qint64 minimum=std::numeric_limits<qint64>::max(),maximum=0;
    void add(const Row& r) {minimum=qMin(minimum,r.elapsed);maximum=qMax(maximum,r.elapsed);++calls;total+=r.elapsed;self+=r.self;cpu+=r.cpu;}
};
using Stats=QMap<QString,Stat>;
QString ms(qint64 us) {return QString::number(us/1000.,'f',3);}
QString memory(DWORD pid) {
    HANDLE h=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|PROCESS_VM_READ,FALSE,pid);
    PROCESS_MEMORY_COUNTERS_EX c{};
    if(!h) return "—";
    bool ok=GetProcessMemoryInfo(h,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c),sizeof(c));
    CloseHandle(h);
    if(!ok) return "—";
    return QString("%1 / %2 MB").arg(c.WorkingSetSize/1048576).arg(c.PrivateUsage/1048576);
}
QString workers(DWORD pid) {
    auto snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snapshot==INVALID_HANDLE_VALUE) return "—";
    PROCESSENTRY32W e{};
    e.dwSize=sizeof(e);
    QStringList list;
    if(Process32FirstW(snapshot,&e)) do {
        if(e.th32ParentProcessID==pid && e.th32ProcessID!=GetCurrentProcessId())
            list<<QString::fromWCharArray(e.szExeFile)+" "+memory(e.th32ProcessID);
    } while(Process32NextW(snapshot,&e));
    CloseHandle(snapshot);
    return list.isEmpty()?QStringLiteral("없음"):list.join("   ");
}
struct View {
    QTreeWidget *tree, *functions, *time;
    QStackedWidget* stack;
    QStackedWidget* create() {
        stack=new QStackedWidget;
        tree=new QTreeWidget;
        functions=new QTreeWidget;
        time=new QTreeWidget;
        stack->addWidget(tree);
        stack->addWidget(functions);
        stack->addWidget(time);
        functions->setHeaderLabels({"함수","호출","전체(ms)","평균(ms)","최소(ms)","최대(ms)"});
        functions->setRootIsDecorated(false);
        tree->setHeaderLabels({"모듈 / 함수","호출","총 시간 (ms)","자체 시간 (ms)","CPU 시간 (ms)","비중"});
        time->setHeaderLabels({"레인","이벤트","시작 (ms)","소요 시간 (ms)","자체 CPU (ms)","자체 Wall (ms)","타임라인"});
        for(auto* t:{tree,functions,time}) {
            t->setAlternatingRowColors(true);
            t->setUniformRowHeights(true);
            t->header()->setStretchLastSection(false);
            t->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        }
        tree->header()->setSectionResizeMode(0,QHeaderView::Stretch);
        time->header()->setSectionResizeMode(6,QHeaderView::Stretch);
        time->setRootIsDecorated(false);
        functions->header()->setSectionResizeMode(0,QHeaderView::Stretch);
        return stack;
    }
    void render(const Stats& stats,const Stats& flat,const QVector<Row>& events,qint64 origin) {
        functions->clear();
        for(auto it=flat.cbegin(); it!=flat.cend(); ++it) {
            const auto& v=it.value();
            new QTreeWidgetItem(functions,{it.key(),QString::number(v.calls),ms(v.total),
                ms(v.total/v.calls),ms(v.minimum),ms(v.maximum)});
        }
        QMap<QString,bool> expanded;
        for(QTreeWidgetItemIterator it(tree);*it;++it)
            expanded[(*it)->data(0,Qt::UserRole).toString()]=(*it)->isExpanded();
        tree->clear();
        qint64 total=0;
        for(auto it=stats.begin();it!=stats.end();++it)
            if(!it.key().contains('\t')) total+=it->self;
        QMap<QString,QTreeWidgetItem*> nodes;
        for(auto it=stats.begin();it!=stats.end();++it) {
            auto key=it.key();
            int sep=key.lastIndexOf('\t');
            auto* item=sep<0?new QTreeWidgetItem(tree):new QTreeWidgetItem(nodes.value(key.left(sep)));
            nodes[key]=item;
            item->setData(0,Qt::UserRole,key);
            const auto& s=it.value();
            QStringList cells{key.mid(sep+1),QString::number(s.calls),ms(s.total),ms(s.self),ms(s.cpu),
                QString::number(100.*s.self/qMax<qint64>(1,total),'f',1)+"%"};
            for(int i=0;i<cells.size();++i)item->setText(i,cells[i]);
            item->setExpanded(expanded.value(key,true));
        }
        time->clear();
        if(events.isEmpty())return;
        auto first=events.first().start;
        qint64 span=1;
        for(auto& r:events)span=qMax(span,r.start+r.elapsed-first);
        for(auto& r:events) {
            auto* item=new QTreeWidgetItem(time,{r.lane,r.name,ms(r.start-origin),ms(r.elapsed),ms(r.cpu),ms(r.self)});
            QPixmap bar(qMax(50,time->columnWidth(6)-10),12);
            bar.fill(Qt::transparent);
            QPainter paint(&bar);
            paint.fillRect(int((r.start-first)*bar.width()/span),2,qMax(2,int(r.elapsed*bar.width()/span)),8,
                           r.elapsed>=16000?QColor("#d97706"):QColor("#397bd4"));
            paint.end();
            item->setData(6,Qt::DecorationRole,bar);
        }
    }
    QString copy() const {
        QStringList lines;
        {
            auto* widget=static_cast<QTreeWidget*>(stack->currentWidget());
            auto row=[&](QTreeWidgetItem* item) {
                QStringList columns;
                for(int i=0;i<widget->columnCount();++i) columns<<item->text(i);
                lines<<columns.join('\t');
            };
            row(widget->headerItem());
            for(QTreeWidgetItemIterator it(widget);*it;++it)row(*it);
        }
        return lines.join('\n');
    }
};
void send(const char* cmd) {
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),cmd,DWORD(strlen(cmd)),&written,nullptr);
}
}

int inspect(QApplication& app,const QString& pid) {
    const DWORD parent=pid.toUInt();
    if(!parent) return 2;
    QWidget panel;
    panel.resize(1150,720);
    panel.setWindowTitle("Leaflet · 함수 검사기");
    auto* box=new QVBoxLayout(&panel);
    auto* controls=new QHBoxLayout;
    auto* pause=new QPushButton("일시 정지");
    auto* reset=new QPushButton("초기화");
    auto* copy=new QPushButton("표 복사");
    for(auto* b:{pause,reset,copy})controls->addWidget(b);
    auto* display=new QComboBox;
    display->addItems({"모듈별","함수별","타임라인"});
    display->setAccessibleName("검사기 표시 방식");
    controls->addWidget(display);
    controls->addStretch();
    box->addLayout(controls);
    auto* mem=new QLabel;
    auto* worker=new QLabel;
    auto* status=new QLabel;
    for(auto* label:{mem,worker,status})box->addWidget(label);
    box->addWidget(new QLabel("비중은 자체 경과 시간 기준입니다. GPU 요청과 완료는 호스트 측 측정값입니다. 누적 타임라인은 최근 500건을 표시합니다."));
    auto* tabs=new QTabWidget;
    View live,all;
    tabs->addTab(live.create(),"실시간 (1초)");
    tabs->addTab(all.create(),"실행 중 누적");
    box->addWidget(tabs);
    for(auto* stack:{live.stack,all.stack})
        QObject::connect(display,&QComboBox::currentIndexChanged,stack,&QStackedWidget::setCurrentIndex);
    QMap<qint64,QString> paths;
    Stats totals,flat;
    qint64 video=-1;
    QVector<Row> events;
    qint64 origin=0, dropped=0, count=0;
    bool paused=false;
    QObject::connect(pause,&QPushButton::clicked,&panel,[&]{
        paused=!paused;
        send(paused?"pause\n":"resume\n");
        pause->setText(paused?"계속 기록":"일시 정지");
    });
    QObject::connect(reset,&QPushButton::clicked,&panel,[&]{
        send("reset\n");
        totals.clear();flat.clear();paths.clear();events.clear();origin=count=dropped=0;
        live.render({}, {}, {},0);all.render({}, {}, {},0);
        status->clear();
    });
    QObject::connect(copy,&QPushButton::clicked,&panel,[&]{
        app.clipboard()->setText((tabs->currentIndex()?all:live).copy());
    });
    QByteArray input;
    QTimer read, refresh;
    QObject::connect(&read,&QTimer::timeout,&panel,[&]{
        HANDLE pipe=GetStdHandle(STD_INPUT_HANDLE);
        DWORD avail=0,n=0;
        if(!PeekNamedPipe(pipe,nullptr,0,nullptr,&avail,nullptr)){app.quit();return;}
        if(!avail)return;
        QByteArray block(int(qMin<DWORD>(avail,1048576)),Qt::Uninitialized);
        if(!ReadFile(pipe,block.data(),DWORD(block.size()),&n,nullptr)){app.quit();return;}
        input.append(block.constData(),n);
        qsizetype end;
        while((end=input.indexOf('\n'))>=0){
            auto data=QJsonDocument::fromJson(input.left(end)).array();
            input.remove(0,end+1);
            if(paused || data.size()<4) continue;
            auto gui=data.at(1).toInteger();
            dropped=data.at(2).toInteger();
            video=data.at(3).toInteger();
            for(int i=4;i<data.size();++i){
                auto a=data.at(i).toArray();
                if(a.size()!=8 && a.size()!=9) continue;
                auto name=a.at(0).toString();
                auto tid=a.at(7).toInteger();
                QString overrideMod=(a.size()==9)?a.at(8).toString():QString();
                QString mod=overrideMod.isEmpty()?moduleFor(name):overrideMod;
                QString lane=overrideMod.isEmpty()?(tid==gui?"UI":"CPU "+QString::number(tid)):overrideMod;
                Row r{mod,name,lane,a.at(1).toInteger(),
                    a.at(2).toInteger(),a.at(3).toInteger(),a.at(4).toInteger(),a.at(5).toInteger(),a.at(6).toInteger()};
                if(!origin || origin>r.start)origin=r.start;
                events.append(r);
                ++count;
            }
        }
    });


    QObject::connect(&refresh,&QTimer::timeout,&panel,[&]{
        mem->setText("메모리 (작업 집합 / 전용)    Leaflet  "+memory(parent)+"    검사기  "+memory(GetCurrentProcessId())+"    GPU 메모리  "+(video<0?QString("—"):QString::number(video/1048576)+" MiB"));
        worker->setText("워커    "+workers(parent));
        if(paused)return;
        Stats recent,recentFlat;
        QVector<Row> window;
        std::sort(events.begin(),events.end(),[](const Row&a,const Row&b){return a.id<b.id;});
        const auto cutoff=now()-1000000;
        for(auto& r:events){
            QString parentPath=paths.value(r.parent);
            QString key=(parentPath.startsWith(r.module+"\t")?parentPath:r.module)+"\t"+r.name;
            paths[r.id]=key;
            if(!r.counted){
                r.counted=true;
                flat[r.name].add(r);
                totals[r.module].add(r);
                totals[key].add(r);
            }
            if(r.start+r.elapsed>=cutoff){
                recentFlat[r.name].add(r);
                recent[r.module].add(r);
                recent[key].add(r);
                window.append(r);
            }
        }

        while(events.size()>500){paths.remove(events.first().id);events.removeFirst();}
        if(window.size()>500)window=window.sliced(window.size()-500);
        live.render(recent,recentFlat,window,origin);
        all.render(totals,flat,events,origin);
        status->setText(QString("기록 %1건    누락 %2건").arg(count).arg(dropped));
        panel.setWindowTitle(QString("Leaflet · 함수 검사기 (%1)").arg(count));
    });
    read.start(80);refresh.start(1000);
    panel.show();
    return app.exec();
}
}
