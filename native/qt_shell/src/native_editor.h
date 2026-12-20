#pragma once
#include "main_window.h"
#include "scene_service.h"
#include <QCoreApplication>
#include <functional>
#include <QDialog>
#include <QFileDialog>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QSaveFile>
#include <QToolBar>
#include <QVBoxLayout>

class EditDialog final : public QDialog {
public:
    using QDialog::QDialog;
    bool dirty = false, busy = false;
    void reject() override {
        if (!busy && (!dirty || QMessageBox::question(this, "PDF 편집", "저장하지 않은 변경 사항을 버릴까요?") == QMessageBox::Yes))
            QDialog::reject();
    }
};

inline void editPdf(QWidget* parent, const QString& path) {
    QTemporaryDir tmp;
    EditDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.resize(1100, 800);
    dialog.setWindowTitle("PDF 편집 · " + QFileInfo(path).fileName());
    auto warn = [&](QString message){ QMessageBox::warning(&dialog, "PDF 편집", message); };
    const QString source = tmp.filePath("original.pdf");
    if (!tmp.isValid() || !QFile::copy(path, source)) return warn("작업 복사본을 만들 수 없습니다.");
    auto* layout = new QVBoxLayout(&dialog);
    auto* bar = new QToolBar(&dialog);
    layout->addWidget(bar);
    SceneService service(nullptr);
    ReaderTab reader(&service, 200, false, false, false, &dialog);
    layout->addWidget(&reader);
    QString error;
    if (!reader.openPath(source, &error)) return warn(error);
    QJsonArray history, saved;
    int cursor = 0, revision = 0;
    QString current = source;
    std::function<void(QJsonArray,int,int,bool)> runEdit = [&](QJsonArray ops, int spans, int target, bool append){
        auto* proc = new QProcess(&dialog);
        const QString bundled = QCoreApplication::applicationDirPath()+"/leaflet-editor.exe";
        QString program = bundled;
        QStringList args;
        if (!QFile::exists(program)) {
            program = qEnvironmentVariable("LEAFLET_PYTHON_EXE", "python");
            proc->setWorkingDirectory(qEnvironmentVariable("LEAFLET_REPO_ROOT"));
            args << "-m" << "pdfeditor.native_editor_worker";
        }
        QString output = tmp.filePath(QString::number(++revision)+".pdf");
        QJsonObject req{{"source",source},{"operations",ops},{"output",output}};
        if (spans >= 0) req.insert("spans", spans);
        dialog.busy = true;
        bar->setEnabled(false);
        QObject::connect(proc,&QProcess::errorOccurred,&dialog,[&,proc](QProcess::ProcessError e){
            if (e != QProcess::FailedToStart) return;
            dialog.busy=false;
            bar->setEnabled(true);
            proc->deleteLater();
            warn("편집 프로세스를 시작할 수 없습니다.");
        });
        QObject::connect(proc,&QProcess::finished,&dialog,[&,proc,output,ops,target,append,spans](int code,QProcess::ExitStatus status){
            auto reply = QJsonDocument::fromJson(proc->readAllStandardOutput()).object();
            proc->deleteLater();
            dialog.busy=false;
            bar->setEnabled(true);
            if (code || status != QProcess::NormalExit || reply.isEmpty() || reply.contains("error"))
                return warn(reply.value("error").toString("편집에 실패했습니다."));
            if (spans >= 0) {
                auto texts=reply.value("texts").toArray();
                QStringList labels;
                for (int i=0;i<texts.size();++i) labels << QString::number(i+1)+" · "+texts.at(i).toString();
                if (labels.isEmpty()) return warn("편집 가능한 텍스트가 없습니다.");
                bool ok=false;
                QString label=QInputDialog::getItem(&dialog,"텍스트 수정","원문",labels,0,false,&ok);
                if (!ok) return;
                int idx=labels.indexOf(label);
                QString original=texts.at(idx).toString();
                QString replacement=QInputDialog::getText(&dialog,"텍스트 수정","새 내용",QLineEdit::Normal,original,&ok);
                if (!ok || replacement==original) return;
                auto next=ops;
                next.append(QJsonObject{{"action","replace"},{"page",spans},{"index",idx},{"original",original},{"text",replacement}});
                runEdit(next, -1, spans, true);
                return;
            }
            if (!reader.openPath(output,&error)) return warn(error);
            reader.canvas()->goToPage(qBound(0,target,reader.canvas()->pageCount()-1));
            if (current!=source) QFile::remove(current);
            current=output;
            if (append) history=ops;
            cursor=int(ops.size());
            dialog.dirty=ops!=saved;
        });
        proc->start(program,args);
        proc->write(QJsonDocument(req).toJson());
        proc->closeWriteChannel();
    };
    auto prefix=[&](int n){
        QJsonArray ops;
        for(int i=0;i<n;++i) ops.append(history.at(i));
        return ops;
    };
    auto action=[&](QString title,QString key){
        QObject::connect(bar->addAction(title),&QAction::triggered,&dialog,[&,key]{
            int page=reader.canvas()->currentPage(), target=page;
            int count=reader.canvas()->pageCount();
            bool ok=true;
            auto ops=prefix(cursor);
            if (key=="save") {
                auto dest=QFileDialog::getSaveFileName(&dialog,"다른 이름으로 저장",{},"PDF (*.pdf)");
                if (dest.isEmpty()) return;
                if (!dest.endsWith(".pdf",Qt::CaseInsensitive)) dest+=".pdf";
                if (QFileInfo(dest)==QFileInfo(path)) return warn("원본과 다른 파일을 선택하세요.");
                QFile src(current);
                QSaveFile dst(dest);
                if (!src.open(QIODevice::ReadOnly)||!dst.open(QIODevice::WriteOnly)) return warn("저장할 수 없습니다.");
                while(!src.atEnd()){
                    auto block=src.read(1048576);
                    if(block.isEmpty()||dst.write(block)!=block.size()) return warn("복사 오류");
                }
                if(!dst.commit()) return warn(dst.errorString());
                saved=ops;
                dialog.dirty=false;
                return;
            }
            if(key=="undo" || key=="redo"){
                int n=cursor+(key=="undo"?-1:1);
                if(n>=0 && n<=history.size()) runEdit(prefix(n),-1,page,false);
                return;
            }
            if(key=="ocr"){
                auto* proc=new QProcess(&dialog);
                const auto appDir=QCoreApplication::applicationDirPath();
                QString program=appDir+"/ocr/leaflet-ocr.exe";
                QStringList args;
                if (!QFile::exists(program)) program=appDir+"/../Leaflet-ocr/leaflet-ocr.exe";
                if (!QFile::exists(program)) {
                    program=qEnvironmentVariable("LEAFLET_PYTHON_EXE","python");
                    proc->setWorkingDirectory(qEnvironmentVariable("LEAFLET_REPO_ROOT"));
                    args << "-m" << "pdfeditor.ocr_subprocess";
                }
                dialog.busy=true;
                bar->setEnabled(false);
                dialog.setCursor(Qt::BusyCursor);
                QObject::connect(proc,&QProcess::errorOccurred,&dialog,[&,proc](QProcess::ProcessError e){
                    if(e!=QProcess::FailedToStart) return;
                    dialog.busy=false;
                    bar->setEnabled(true);
                    dialog.unsetCursor();
                    proc->deleteLater();
                    warn("OCR 워커를 시작할 수 없습니다.");
                });
                QObject::connect(proc,&QProcess::finished,&dialog,[&,proc,ops,page](int code,QProcess::ExitStatus status){
                    auto lines=proc->readAllStandardOutput().split('\n');
                    proc->deleteLater();
                    dialog.busy=false;
                    bar->setEnabled(true);
                    dialog.unsetCursor();
                    QJsonArray items;
                    for(const auto& line:lines){
                        auto obj=QJsonDocument::fromJson(line).object();
                        if(obj["type"]=="error") return warn(obj["message"].toString());
                        if(obj["type"]=="page") items=obj["items"].toArray();
                    }
                    if(code || status!=QProcess::NormalExit) return warn("OCR 작업에 실패했습니다.");
                    if(items.isEmpty()) return warn("인식한 텍스트가 없습니다.");
                    auto next=ops;
                    next.append(QJsonObject{{"action","ocr"},{"page",page},{"items",items}});
                    runEdit(next,-1,page,true);
                });
                proc->start(program,args);
                proc->write(QJsonDocument(QJsonObject{{"path",current},{"pages",QJsonArray{page}}}).toJson(QJsonDocument::Compact)+"\n");
                proc->closeWriteChannel();
                return;
            }
            if(key=="replace") return runEdit(ops,page,page,false);
            QJsonObject op{{"action",key},{"page",page}};
            if(key=="rotate") op.insert("degrees",90);
            else if(key=="move"){
                target=QInputDialog::getInt(&dialog,"페이지 이동","대상 페이지",page+1,1,count,1,&ok)-1;
                op.insert("target",target);
            } else if(key=="insert"){
                QString file=QFileDialog::getOpenFileName(&dialog,"현재 페이지 뒤에 삽입",{},"PDF (*.pdf)");
                if(file.isEmpty()) return;
                auto copy=tmp.filePath("insert-"+QString::number(++revision)+".pdf");
                if(!QFile::copy(file,copy)) return warn("삽입 파일 복사 오류");
                op.insert("file",copy);
                ++target;
            } else if(key=="delete"){
                if(count<=1) return warn("마지막 페이지는 삭제할 수 없습니다.");
            } else if(key=="crop"){
                double f=QInputDialog::getInt(&dialog,"자르기","각 변에서 제거할 비율 (%)",5,1,45,1,&ok)/100.;
                op.insert("fractions",QJsonArray{f,f,1-f,1-f});
            } else {
                op.insert("text",QInputDialog::getText(&dialog,"PDF 편집","내용",QLineEdit::Normal,{},&ok));
                if(!ok || op["text"].toString().isEmpty()) return;
                if(key=="text" || key=="note"){
                    for(QString axis : {QString("x"),QString("y")}) {
                        op.insert(axis,QInputDialog::getInt(&dialog,"위치",axis+" (pt)",72,0,100000,1,&ok));
                        if(!ok) return;
                    }
                    op.insert("size",12);
                }
            }
            if(!ok) return;
            ops.append(op);
            runEdit(ops,-1,target,true);
        });
    };
    action("다른 이름으로 저장","save"); action("실행 취소","undo"); action("다시 실행","redo");
    bar->addSeparator();
    action("회전","rotate"); action("이동","move"); action("삭제","delete"); action("삽입","insert");
    action("자르기","crop"); action("텍스트 수정","replace"); action("텍스트 추가","text");
    action("현재 페이지 OCR","ocr"); action("메모","note"); action("책갈피","bookmark"); action("워터마크","watermark");
    dialog.exec();
}
