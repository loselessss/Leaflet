#include "hwpx_editor_dialog.h"
#include "i18n.h"

#include "fluent_theme.h"
#include "pdf_tools_dialogs.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QSplitter>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QVector>
#include <memory>

namespace {

struct HwpxRunItem {
    int index = 0;
    QString section;
    int paragraph = 0;
    bool cell = false;
    QString text;
};

struct HwpxMemoItem {
    int index = 0;
    QString section;
    QString author;
    QString text;
    QString anchorText;
    bool editable = true;
};

struct HwpxPendingMemoAdd {
    int runIndex = 0;
    QString author;
    QString text;
};

} // namespace

QWidget* createHwpxEditorPanel(
    const QString& hwpxPath,
    bool darkTheme,
    HwpxEditorPanelCallbacks callbacks,
    QWidget* parent) {
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(
            parent,
            QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("hwpx_inspect")},
                {QStringLiteral("source"), hwpxPath},
            },
            &reply,
            &err,
            60000)) {
        QMessageBox::warning(
            parent,
            trKo("HWPX 편집"),
            err.isEmpty() ? trKo("HWPX 문서를 읽지 못했습니다.") : err);
        return nullptr;
    }

    struct PanelState {
        QVector<HwpxRunItem> runs;
        QVector<HwpxMemoItem> memos;
        QHash<int, QString> textEdits;
        QVector<QPair<int, QString>> textUndoStack;
        QHash<int, QString> memoEdits;
        QSet<int> memoDeletes;
        QVector<HwpxPendingMemoAdd> memoAdds;
        QString hwpxPath;
        bool darkTheme = false;
        HwpxEditorPanelCallbacks callbacks;
    };
    auto st = std::make_shared<PanelState>();
    st->hwpxPath = hwpxPath;
    st->darkTheme = darkTheme;
    st->callbacks = std::move(callbacks);

    for (const auto& v : reply.value(QStringLiteral("runs")).toArray()) {
        const QJsonObject o = v.toObject();
        HwpxRunItem r;
        r.index = o.value(QStringLiteral("index")).toInt(st->runs.size());
        r.section = o.value(QStringLiteral("section")).toString();
        r.paragraph = o.value(QStringLiteral("paragraph")).toInt(0);
        r.cell = o.value(QStringLiteral("cell")).toBool(false);
        r.text = o.value(QStringLiteral("text")).toString();
        st->runs.append(r);
    }
    for (const auto& v : reply.value(QStringLiteral("memos")).toArray()) {
        const QJsonObject o = v.toObject();
        HwpxMemoItem m;
        m.index = o.value(QStringLiteral("index")).toInt(st->memos.size());
        m.section = o.value(QStringLiteral("section")).toString();
        m.author = o.value(QStringLiteral("author")).toString();
        m.text = o.value(QStringLiteral("text")).toString();
        m.anchorText = o.value(QStringLiteral("anchor_text")).toString();
        m.editable = o.value(QStringLiteral("editable")).toBool(true);
        st->memos.append(m);
    }

    auto* panel = new QWidget(parent);
    panel->setObjectName(QStringLiteral("hwpxDockedEditorPanel"));
    panel->setMinimumWidth(340);
    auto* root = new QVBoxLayout(panel);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto* titleLbl = new QLabel(trKo("<b>HWPX 편집</b> · %1").arg(QFileInfo(hwpxPath).fileName()), panel);
    root->addWidget(titleLbl);
    auto* header = new QLabel(
        trKo("항목을 클릭하면 미리보기에서 위치로 이동합니다. 저장 시 실시간 갱신됩니다."),
        panel);
    header->setProperty("role", QStringLiteral("secondary"));
    header->setWordWrap(true);
    root->addWidget(header);

    auto* tabs = new QTabWidget(panel);
    auto* statusLbl = new QLabel(trKo("변경 사항 없음"), panel);
    statusLbl->setProperty("role", QStringLiteral("secondary"));
    auto updateStatus = [st, statusLbl]() {
        const int total = st->textEdits.size() + st->memoEdits.size() + st->memoDeletes.size() + st->memoAdds.size();
        if (total == 0) {
            statusLbl->setText(trKo("변경 사항 없음"));
        } else {
            statusLbl->setText(
                trKo("변경됨 · 텍스트 %1 · 메모 수정 %2 · 삭제 %3 · 추가 %4")
                    .arg(st->textEdits.size())
                    .arg(st->memoEdits.size())
                    .arg(st->memoDeletes.size())
                    .arg(st->memoAdds.size()));
        }
    };

    // --- Tab 1: Body & table text runs ---
    auto* textTab = new QWidget(tabs);
    auto* textLayout = new QVBoxLayout(textTab);
    textLayout->setContentsMargins(6, 6, 6, 6);
    textLayout->setSpacing(6);

    auto* filterEdit = new QLineEdit(textTab);
    filterEdit->setPlaceholderText(trKo("본문 · 표 텍스트 검색…"));
    filterEdit->setClearButtonEnabled(true);
    textLayout->addWidget(filterEdit);

    auto* runList = new QListWidget(textTab);
    runList->setMinimumHeight(140);
    textLayout->addWidget(runList, 1);

    auto* runMeta = new QLabel(trKo("목록에서 수정할 텍스트를 선택하세요."), textTab);
    runMeta->setProperty("role", QStringLiteral("secondary"));
    auto* runEdit = new QLineEdit(textTab);
    runEdit->setPlaceholderText(trKo("새 텍스트 (줄바꿈 불가)"));
    runEdit->setEnabled(false);

    auto* runBtns = new QHBoxLayout();
    auto* applyRunBtn = new QPushButton(trKo("적용"), textTab);
    applyRunBtn->setProperty("accent", true);
    applyRunBtn->setEnabled(false);
    auto* undoRunBtn = new QPushButton(trKo("되돌리기"), textTab);
    undoRunBtn->setEnabled(false);
    auto* addMemoHereBtn = new QPushButton(trKo("메모 추가…"), textTab);
    addMemoHereBtn->setEnabled(false);
    runBtns->addWidget(applyRunBtn);
    runBtns->addWidget(undoRunBtn);
    runBtns->addStretch(1);
    runBtns->addWidget(addMemoHereBtn);

    textLayout->addWidget(runMeta);
    textLayout->addWidget(runEdit);
    textLayout->addLayout(runBtns);
    tabs->addTab(textTab, trKo("본문 · 표 (%1)").arg(st->runs.size()));

    // --- Tab 2: Memos ---
    auto* memoTab = new QWidget(tabs);
    auto* memoLayout = new QVBoxLayout(memoTab);
    memoLayout->setContentsMargins(6, 6, 6, 6);
    memoLayout->setSpacing(6);

    auto* memoList = new QListWidget(memoTab);
    memoList->setMinimumHeight(140);
    memoLayout->addWidget(memoList, 1);

    auto* memoMeta = new QLabel(trKo("목록에서 메모를 선택하세요."), memoTab);
    memoMeta->setProperty("role", QStringLiteral("secondary"));
    auto* memoEdit = new QPlainTextEdit(memoTab);
    memoEdit->setMaximumHeight(110);
    memoEdit->setEnabled(false);
    auto* memoBtns = new QHBoxLayout();
    auto* jumpMemoBtn = new QPushButton(trKo("위치로 이동"), memoTab);
    jumpMemoBtn->setEnabled(false);
    auto* applyMemoBtn = new QPushButton(trKo("수정 적용"), memoTab);
    applyMemoBtn->setEnabled(false);
    auto* delMemoBtn = new QPushButton(trKo("삭제"), memoTab);
    delMemoBtn->setEnabled(false);
    memoBtns->addWidget(jumpMemoBtn);
    memoBtns->addWidget(applyMemoBtn);
    memoBtns->addWidget(delMemoBtn);
    memoBtns->addStretch(1);

    memoLayout->addWidget(memoMeta);
    memoLayout->addWidget(memoEdit);
    memoLayout->addLayout(memoBtns);
    tabs->addTab(memoTab, trKo("메모 (%1)").arg(st->memos.size()));
    root->addWidget(tabs, 1);

    auto currentRunIdx = [runList]() -> int {
        auto* it = runList->currentItem();
        return it ? it->data(Qt::UserRole).toInt() : -1;
    };

    auto rebuildRunList = [st, filterEdit, runList]() {
        const QString q = filterEdit->text().trimmed();
        const int prevIdx = runList->currentItem() ? runList->currentItem()->data(Qt::UserRole).toInt() : -1;
        runList->blockSignals(true);
        runList->clear();
        int restoreRow = -1;
        for (const auto& r : st->runs) {
            const QString current = st->textEdits.contains(r.index) ? st->textEdits.value(r.index) : r.text;
            if (!q.isEmpty() && !current.contains(q, Qt::CaseInsensitive) &&
                !r.text.contains(q, Qt::CaseInsensitive)) {
                continue;
            }
            const QString badge = r.cell ? trKo("[표] ") : trKo("[본문] ");
            const QString mark = st->textEdits.contains(r.index) ? QStringLiteral("* ") : QString();
            const QString preview = current.left(60).replace(QLatin1Char('\n'), QLatin1Char(' '));
            auto* item = new QListWidgetItem(mark + badge + preview);
            item->setData(Qt::UserRole, r.index);
            runList->addItem(item);
            if (r.index == prevIdx) restoreRow = runList->count() - 1;
        }
        if (restoreRow >= 0) runList->setCurrentRow(restoreRow);
        runList->blockSignals(false);
    };

    auto syncRunPanel = [st, currentRunIdx, runMeta, runEdit, applyRunBtn, addMemoHereBtn, undoRunBtn]() {
        const int idx = currentRunIdx();
        if (idx < 0 || idx >= st->runs.size()) {
            runEdit->setEnabled(false);
            applyRunBtn->setEnabled(false);
            addMemoHereBtn->setEnabled(false);
            return;
        }
        const auto& r = st->runs[idx];
        const QString cur = st->textEdits.contains(r.index) ? st->textEdits.value(r.index) : r.text;
        runMeta->setText(trKo("%1 · %2 · 문단 %3")
                             .arg(r.section, r.cell ? trKo("표 셀") : trKo("본문"))
                             .arg(r.paragraph + 1));
        runEdit->setEnabled(true);
        runEdit->setText(cur);
        applyRunBtn->setEnabled(true);
        addMemoHereBtn->setEnabled(true);
        undoRunBtn->setEnabled(!st->textUndoStack.isEmpty());
    };

    auto updateMemoTabTitle = [st, tabs]() {
        int activeCount = 0;
        for (const auto& m : st->memos) {
            if (!st->memoDeletes.contains(m.index)) ++activeCount;
        }
        activeCount += st->memoAdds.size();
        tabs->setTabText(1, trKo("메모 (%1)").arg(activeCount));
    };

    auto syncMemoPanel = [st, memoList, memoMeta, memoEdit, jumpMemoBtn, applyMemoBtn, delMemoBtn]() {
        auto* it = memoList->currentItem();
        if (!it) {
            memoEdit->clear();
            memoEdit->setEnabled(false);
            jumpMemoBtn->setEnabled(false);
            applyMemoBtn->setEnabled(false);
            delMemoBtn->setEnabled(false);
            return;
        }
        const bool isNew = it->data(Qt::UserRole + 1).toBool();
        const int idx = it->data(Qt::UserRole).toInt();
        if (isNew && idx >= 0 && idx < st->memoAdds.size()) {
            const auto& ma = st->memoAdds[idx];
            memoMeta->setText(trKo("새 메모 · %1").arg(ma.author));
            memoEdit->setPlainText(ma.text);
            memoEdit->setEnabled(true);
            jumpMemoBtn->setEnabled(ma.runIndex >= 0 && ma.runIndex < st->runs.size());
            applyMemoBtn->setEnabled(true);
            delMemoBtn->setEnabled(true);
            delMemoBtn->setText(trKo("추가 취소"));
        } else if (!isNew && idx >= 0 && idx < st->memos.size()) {
            const auto& m = st->memos[idx];
            const bool deleted = st->memoDeletes.contains(m.index);
            memoMeta->setText(QStringLiteral("%1 · %2").arg(
                m.section, m.author.isEmpty() ? trKo("작성자 없음") : m.author));
            memoEdit->setPlainText(st->memoEdits.contains(m.index) ? st->memoEdits.value(m.index) : m.text);
            memoEdit->setEnabled(m.editable && !deleted);
            jumpMemoBtn->setEnabled(!m.anchorText.trimmed().isEmpty());
            applyMemoBtn->setEnabled(m.editable && !deleted);
            delMemoBtn->setEnabled(m.editable);
            delMemoBtn->setText(deleted ? trKo("삭제 복구") : trKo("삭제"));
        }
    };

    auto rebuildMemoList = [st, memoList, syncMemoPanel, updateMemoTabTitle]() {
        const int prevRow = memoList->currentRow();
        const bool hasPrev = (memoList->currentItem() != nullptr);
        const bool prevIsNew = hasPrev && memoList->currentItem()->data(Qt::UserRole + 1).toBool();
        const int prevIdx = hasPrev ? memoList->currentItem()->data(Qt::UserRole).toInt() : -1;
        memoList->blockSignals(true);
        memoList->clear();
        int restoreRow = -1;
        for (const auto& m : st->memos) {
            const bool deleted = st->memoDeletes.contains(m.index);
            const QString cur = st->memoEdits.contains(m.index) ? st->memoEdits.value(m.index) : m.text;
            const QString prefix = deleted ? trKo("[삭제됨] ")
                                           : (st->memoEdits.contains(m.index) ? QStringLiteral("* ") : QString());
            auto* item = new QListWidgetItem(
                prefix + QStringLiteral("%1: %2").arg(
                             m.author.isEmpty() ? trKo("작성자 없음") : m.author,
                             cur.left(45).replace(QLatin1Char('\n'), QLatin1Char(' '))));
            item->setData(Qt::UserRole, m.index);
            item->setData(Qt::UserRole + 1, false);
            memoList->addItem(item);
            if (hasPrev && !prevIsNew && m.index == prevIdx) restoreRow = memoList->count() - 1;
        }
        for (int i = 0; i < st->memoAdds.size(); ++i) {
            const auto& ma = st->memoAdds[i];
            auto* item = new QListWidgetItem(
                trKo("[새 메모] %1: %2").arg(ma.author, ma.text.left(45).replace(QLatin1Char('\n'), QLatin1Char(' '))));
            item->setData(Qt::UserRole, i);
            item->setData(Qt::UserRole + 1, true);
            memoList->addItem(item);
            if (hasPrev && prevIsNew && i == prevIdx) restoreRow = memoList->count() - 1;
        }
        if (restoreRow < 0 && prevRow >= 0 && memoList->count() > 0) {
            restoreRow = std::min(prevRow, memoList->count() - 1);
        }
        if (restoreRow >= 0) memoList->setCurrentRow(restoreRow);
        memoList->blockSignals(false);
        syncMemoPanel();
        updateMemoTabTitle();
    };

    auto commitCurrentRun = [panel, st, currentRunIdx, runEdit, undoRunBtn, rebuildRunList, updateStatus]() -> bool {
        const int idx = currentRunIdx();
        if (idx < 0 || idx >= st->runs.size()) return true;
        const QString newVal = runEdit->text();
        for (const QChar ch : newVal) {
            if (ch.unicode() < 32) {
                QMessageBox::information(panel, trKo("HWPX 편집"),
                                         trKo("텍스트에는 줄바꿈이나 제어 문자를 넣을 수 없습니다."));
                return false;
            }
        }
        const QString prevVal = st->textEdits.contains(idx) ? st->textEdits.value(idx) : st->runs[idx].text;
        if (newVal == prevVal) return true;
        st->textUndoStack.append({idx, prevVal});
        if (newVal == st->runs[idx].text) st->textEdits.remove(idx);
        else st->textEdits.insert(idx, newVal);
        undoRunBtn->setEnabled(!st->textUndoStack.isEmpty());
        rebuildRunList();
        updateStatus();
        return true;
    };

    auto commitCurrentMemo = [st, memoList, memoEdit, rebuildMemoList, updateStatus]() {
        auto* it = memoList->currentItem();
        if (!it) return;
        const bool isNew = it->data(Qt::UserRole + 1).toBool();
        const int idx = it->data(Qt::UserRole).toInt();
        const QString val = memoEdit->toPlainText();
        if (isNew && idx >= 0 && idx < st->memoAdds.size()) {
            if (st->memoAdds[idx].text == val) return;
            st->memoAdds[idx].text = val;
        } else if (!isNew && idx >= 0 && idx < st->memos.size()) {
            if (!st->memos[idx].editable || st->memoDeletes.contains(idx)) return;
            const QString prevVal = st->memoEdits.contains(idx) ? st->memoEdits.value(idx) : st->memos[idx].text;
            if (val == prevVal) return;
            if (val == st->memos[idx].text) st->memoEdits.remove(idx);
            else st->memoEdits.insert(idx, val);
        } else {
            return;
        }
        rebuildMemoList();
        updateStatus();
    };

    auto locateMemo = [st, memoList]() {
        auto* it = memoList->currentItem();
        if (!it || !st->callbacks.onLocateText) return;
        const bool isNew = it->data(Qt::UserRole + 1).toBool();
        const int idx = it->data(Qt::UserRole).toInt();
        QString snippet;
        if (isNew && idx >= 0 && idx < st->memoAdds.size()) {
            const int ri = st->memoAdds[idx].runIndex;
            if (ri >= 0 && ri < st->runs.size()) snippet = st->runs[ri].text.simplified().left(40);
        } else if (!isNew && idx >= 0 && idx < st->memos.size()) {
            snippet = st->memos[idx].anchorText.simplified().left(40);
        }
        if (!snippet.isEmpty()) st->callbacks.onLocateText(snippet);
    };

    QObject::connect(filterEdit, &QLineEdit::textChanged, panel, rebuildRunList);
    QObject::connect(runList, &QListWidget::currentRowChanged, panel, [st, currentRunIdx, syncRunPanel](int) {
        syncRunPanel();
        const int idx = currentRunIdx();
        if (idx >= 0 && idx < st->runs.size() && st->callbacks.onLocateText) {
            const QString snip = st->runs[idx].text.simplified().left(40);
            if (!snip.isEmpty()) st->callbacks.onLocateText(snip);
        }
    });
    QObject::connect(applyRunBtn, &QPushButton::clicked, panel, commitCurrentRun);
    QObject::connect(runEdit, &QLineEdit::returnPressed, panel, commitCurrentRun);
    QObject::connect(undoRunBtn, &QPushButton::clicked, panel, [st, undoRunBtn, rebuildRunList, syncRunPanel, updateStatus]() {
        if (st->textUndoStack.isEmpty()) return;
        const auto last = st->textUndoStack.takeLast();
        if (last.first >= 0 && last.first < st->runs.size()) {
            if (last.second == st->runs[last.first].text) st->textEdits.remove(last.first);
            else st->textEdits.insert(last.first, last.second);
        }
        undoRunBtn->setEnabled(!st->textUndoStack.isEmpty());
        rebuildRunList();
        syncRunPanel();
        updateStatus();
    });
    QObject::connect(addMemoHereBtn, &QPushButton::clicked, panel, [panel, st, currentRunIdx, rebuildMemoList, updateStatus, tabs, memoTab]() {
        const int idx = currentRunIdx();
        if (idx < 0 || idx >= st->runs.size()) return;
        QDialog md(panel);
        md.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        md.setWindowTitle(trKo("새 메모 추가"));
        md.resize(380, 230);
        applyWindowDarkTitleBar(&md, st->darkTheme);
        auto* ml = new QVBoxLayout(&md);
        auto* authorEdit = new QLineEdit(QStringLiteral("Leaflet"), &md);
        auto* bodyEdit = new QPlainTextEdit(&md);
        bodyEdit->setPlaceholderText(trKo("메모 내용을 입력하세요"));
        ml->addWidget(new QLabel(trKo("작성자"), &md));
        ml->addWidget(authorEdit);
        ml->addWidget(new QLabel(trKo("내용"), &md));
        ml->addWidget(bodyEdit, 1);
        auto* mbb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &md);
        QObject::connect(mbb, &QDialogButtonBox::accepted, &md, &QDialog::accept);
        QObject::connect(mbb, &QDialogButtonBox::rejected, &md, &QDialog::reject);
        ml->addWidget(mbb);
        if (md.exec() != QDialog::Accepted || bodyEdit->toPlainText().trimmed().isEmpty()) return;
        st->memoAdds.append({idx, authorEdit->text().trimmed().isEmpty() ? QStringLiteral("Leaflet") : authorEdit->text().trimmed(),
                             bodyEdit->toPlainText()});
        rebuildMemoList();
        updateStatus();
        tabs->setCurrentWidget(memoTab);
    });

    QObject::connect(memoList, &QListWidget::currentRowChanged, panel, [syncMemoPanel, locateMemo](int) {
        syncMemoPanel();
        locateMemo();
    });
    QObject::connect(jumpMemoBtn, &QPushButton::clicked, panel, locateMemo);
    QObject::connect(applyMemoBtn, &QPushButton::clicked, panel, commitCurrentMemo);
    QObject::connect(delMemoBtn, &QPushButton::clicked, panel, [st, memoList, rebuildMemoList, updateStatus]() {
        auto* it = memoList->currentItem();
        if (!it) return;
        const bool isNew = it->data(Qt::UserRole + 1).toBool();
        const int idx = it->data(Qt::UserRole).toInt();
        if (isNew && idx >= 0 && idx < st->memoAdds.size()) {
            st->memoAdds.removeAt(idx);
        } else if (!isNew && idx >= 0 && idx < st->memos.size()) {
            if (st->memoDeletes.contains(idx)) st->memoDeletes.remove(idx);
            else st->memoDeletes.insert(idx);
        }
        rebuildMemoList();
        updateStatus();
    });

    rebuildRunList();
    rebuildMemoList();

    root->addWidget(statusLbl);
    auto* footer = new QHBoxLayout();
    auto* saveBtn = new QPushButton(trKo("저장 (미리보기 갱신)"), panel);
    saveBtn->setProperty("accent", true);
    auto* closeBtn = new QPushButton(trKo("닫기"), panel);
    footer->addStretch(1);
    footer->addWidget(closeBtn);
    footer->addWidget(saveBtn);
    root->addLayout(footer);

    QObject::connect(saveBtn, &QPushButton::clicked, panel, [panel, st, commitCurrentRun, commitCurrentMemo, rebuildRunList, rebuildMemoList, updateStatus]() {
        if (!commitCurrentRun()) return;
        commitCurrentMemo();
        if (st->textEdits.isEmpty() && st->memoEdits.isEmpty() && st->memoDeletes.isEmpty() && st->memoAdds.isEmpty()) {
            return;
        }
        QJsonArray tArr, mArr, dArr, aArr;
        for (auto it = st->textEdits.constBegin(); it != st->textEdits.constEnd(); ++it) {
            tArr.append(QJsonObject{{QStringLiteral("index"), it.key()}, {QStringLiteral("text"), it.value()}});
        }
        for (auto it = st->memoEdits.constBegin(); it != st->memoEdits.constEnd(); ++it) {
            if (st->memoDeletes.contains(it.key())) continue;
            mArr.append(QJsonObject{{QStringLiteral("index"), it.key()}, {QStringLiteral("text"), it.value()}});
        }
        for (const int di : st->memoDeletes) dArr.append(di);
        for (const auto& ma : st->memoAdds) {
            aArr.append(QJsonObject{
                {QStringLiteral("run_index"), ma.runIndex},
                {QStringLiteral("author"), ma.author},
                {QStringLiteral("text"), ma.text},
            });
        }
        QJsonObject saveReply;
        QString saveErr;
        if (!runEditorWorkerSync(
                panel,
                QJsonObject{
                    {QStringLiteral("tool"), QStringLiteral("hwpx_save")},
                    {QStringLiteral("source"), st->hwpxPath},
                    {QStringLiteral("text_edits"), tArr},
                    {QStringLiteral("memo_edits"), mArr},
                    {QStringLiteral("memo_deletes"), dArr},
                    {QStringLiteral("memo_adds"), aArr},
                },
                &saveReply,
                &saveErr,
                60000)) {
            QMessageBox::warning(panel, trKo("HWPX 저장 실패"), saveErr);
            return;
        }
        // Apply edits to in-memory baseline so further edits stay in sync.
        for (auto it = st->textEdits.constBegin(); it != st->textEdits.constEnd(); ++it) {
            if (it.key() >= 0 && it.key() < st->runs.size()) st->runs[it.key()].text = it.value();
        }
        st->textEdits.clear();
        st->textUndoStack.clear();
        st->memoEdits.clear();
        st->memoDeletes.clear();
        st->memoAdds.clear();
        rebuildRunList();
        rebuildMemoList();
        updateStatus();
        if (st->callbacks.onSaved) st->callbacks.onSaved();
    });

    QObject::connect(closeBtn, &QPushButton::clicked, panel, [panel, st]() {
        const bool dirty = !st->textEdits.isEmpty() || !st->memoEdits.isEmpty() ||
                           !st->memoDeletes.isEmpty() || !st->memoAdds.isEmpty();
        if (dirty && QMessageBox::question(
                         panel,
                         trKo("HWPX 편집"),
                         trKo("저장하지 않은 변경 사항이 있습니다.\n변경 사항을 버리고 닫을까요?"),
                         QMessageBox::Yes | QMessageBox::No,
                         QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        if (st->callbacks.onCloseRequested) st->callbacks.onCloseRequested();
    });

    return panel;
}

bool showHwpxEditorDialog(QWidget* parent, const QString& hwpxPath, bool darkTheme) {
    QJsonObject reply;
    QString err;
    if (!runEditorWorkerSync(
            parent,
            QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("hwpx_inspect")},
                {QStringLiteral("source"), hwpxPath},
            },
            &reply,
            &err,
            60000)) {
        QMessageBox::warning(
            parent,
            trKo("HWPX 편집"),
            err.isEmpty() ? trKo("HWPX 문서를 읽지 못했습니다.") : err);
        return false;
    }

    QVector<HwpxRunItem> runs;
    for (const auto& v : reply.value(QStringLiteral("runs")).toArray()) {
        const QJsonObject o = v.toObject();
        HwpxRunItem r;
        r.index = o.value(QStringLiteral("index")).toInt(runs.size());
        r.section = o.value(QStringLiteral("section")).toString();
        r.paragraph = o.value(QStringLiteral("paragraph")).toInt(0);
        r.cell = o.value(QStringLiteral("cell")).toBool(false);
        r.text = o.value(QStringLiteral("text")).toString();
        runs.append(r);
    }

    QVector<HwpxMemoItem> memos;
    for (const auto& v : reply.value(QStringLiteral("memos")).toArray()) {
        const QJsonObject o = v.toObject();
        HwpxMemoItem m;
        m.index = o.value(QStringLiteral("index")).toInt(memos.size());
        m.section = o.value(QStringLiteral("section")).toString();
        m.author = o.value(QStringLiteral("author")).toString();
        m.text = o.value(QStringLiteral("text")).toString();
        m.editable = o.value(QStringLiteral("editable")).toBool(true);
        memos.append(m);
    }

    QDialog dlg(parent);
    dlg.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dlg.setWindowTitle(trKo("HWPX 편집 · %1").arg(QFileInfo(hwpxPath).fileName()));
    dlg.resize(860, 580);
    applyWindowDarkTitleBar(&dlg, darkTheme);

    auto* root = new QVBoxLayout(&dlg);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto* header = new QLabel(
        trKo("원본 HWPX 파일의 서식·레이아웃을 유지하면서 본문·표 셀 일반 텍스트와 메모를 편집합니다."),
        &dlg);
    header->setProperty("role", QStringLiteral("secondary"));
    header->setWordWrap(true);
    root->addWidget(header);

    auto* tabs = new QTabWidget(&dlg);
    QHash<int, QString> textEdits;
    QVector<QPair<int, QString>> textUndoStack;
    QHash<int, QString> memoEdits;
    QSet<int> memoDeletes;
    QVector<HwpxPendingMemoAdd> memoAdds;

    auto* statusLbl = new QLabel(trKo("변경 사항 없음"), &dlg);
    statusLbl->setProperty("role", QStringLiteral("secondary"));
    auto updateStatus = [&]() {
        const int total = textEdits.size() + memoEdits.size() + memoDeletes.size() + memoAdds.size();
        if (total == 0) {
            statusLbl->setText(trKo("변경 사항 없음"));
        } else {
            statusLbl->setText(
                trKo("변경됨 · 텍스트 %1건 · 메모 수정 %2 · 삭제 %3 · 추가 %4")
                    .arg(textEdits.size())
                    .arg(memoEdits.size())
                    .arg(memoDeletes.size())
                    .arg(memoAdds.size()));
        }
    };

    // --- Tab 1: Body & table text runs ---
    auto* textTab = new QWidget(tabs);
    auto* textLayout = new QVBoxLayout(textTab);
    textLayout->setContentsMargins(8, 8, 8, 8);
    textLayout->setSpacing(8);

    auto* filterEdit = new QLineEdit(textTab);
    filterEdit->setPlaceholderText(trKo("본문 · 표 텍스트 검색…"));
    filterEdit->setClearButtonEnabled(true);
    textLayout->addWidget(filterEdit);

    auto* textSplit = new QSplitter(Qt::Horizontal, textTab);
    auto* runList = new QListWidget(textSplit);
    runList->setMinimumWidth(300);

    auto* runRight = new QWidget(textSplit);
    auto* rrLayout = new QVBoxLayout(runRight);
    rrLayout->setContentsMargins(8, 0, 0, 0);
    rrLayout->setSpacing(6);
    auto* runMeta = new QLabel(trKo("왼쪽 목록에서 수정할 텍스트를 선택하세요."), runRight);
    runMeta->setProperty("role", QStringLiteral("secondary"));
    auto* runEdit = new QLineEdit(runRight);
    runEdit->setPlaceholderText(trKo("새 텍스트 (줄바꿈 불가)"));
    runEdit->setEnabled(false);

    auto* runBtns = new QHBoxLayout();
    auto* applyRunBtn = new QPushButton(trKo("적용"), runRight);
    applyRunBtn->setProperty("accent", true);
    applyRunBtn->setEnabled(false);
    auto* undoRunBtn = new QPushButton(trKo("되돌리기"), runRight);
    undoRunBtn->setEnabled(false);
    auto* addMemoHereBtn = new QPushButton(trKo("이 위치에 메모 추가…"), runRight);
    addMemoHereBtn->setEnabled(false);
    runBtns->addWidget(applyRunBtn);
    runBtns->addWidget(undoRunBtn);
    runBtns->addStretch(1);
    runBtns->addWidget(addMemoHereBtn);

    auto* origLbl = new QLabel(runRight);
    origLbl->setWordWrap(true);
    origLbl->setProperty("role", QStringLiteral("secondary"));

    rrLayout->addWidget(runMeta);
    rrLayout->addWidget(runEdit);
    rrLayout->addLayout(runBtns);
    rrLayout->addSpacing(6);
    rrLayout->addWidget(origLbl);
    rrLayout->addStretch(1);

    textSplit->addWidget(runList);
    textSplit->addWidget(runRight);
    textSplit->setSizes({380, 420});
    textLayout->addWidget(textSplit, 1);

    auto rebuildRunList = [&]() {
        const QString q = filterEdit->text().trimmed();
        const int prevIdx = runList->currentItem() ? runList->currentItem()->data(Qt::UserRole).toInt() : -1;
        runList->blockSignals(true);
        runList->clear();
        int restoreRow = -1;
        for (const auto& r : runs) {
            const QString current = textEdits.contains(r.index) ? textEdits.value(r.index) : r.text;
            if (!q.isEmpty() && !current.contains(q, Qt::CaseInsensitive) &&
                !r.text.contains(q, Qt::CaseInsensitive)) {
                continue;
            }
            const QString badge = r.cell ? trKo("[표] ") : trKo("[본문] ");
            const QString mark = textEdits.contains(r.index) ? QStringLiteral("* ") : QString();
            const QString preview = current.left(70).replace(QLatin1Char('\n'), QLatin1Char(' '));
            auto* item = new QListWidgetItem(mark + badge + preview);
            item->setData(Qt::UserRole, r.index);
            runList->addItem(item);
            if (r.index == prevIdx) restoreRow = runList->count() - 1;
        }
        if (restoreRow >= 0) runList->setCurrentRow(restoreRow);
        runList->blockSignals(false);
    };

    auto currentRunIdx = [&]() -> int {
        auto* it = runList->currentItem();
        return it ? it->data(Qt::UserRole).toInt() : -1;
    };

    auto syncRunPanel = [&]() {
        const int idx = currentRunIdx();
        if (idx < 0 || idx >= runs.size()) {
            runEdit->setEnabled(false);
            applyRunBtn->setEnabled(false);
            addMemoHereBtn->setEnabled(false);
            origLbl->clear();
            return;
        }
        const auto& r = runs[idx];
        const QString cur = textEdits.contains(r.index) ? textEdits.value(r.index) : r.text;
        runMeta->setText(
            trKo("%1 · %2 · 문단 %3")
                .arg(r.section, r.cell ? trKo("표 셀") : trKo("본문"))
                .arg(r.paragraph + 1));
        runEdit->setEnabled(true);
        runEdit->setText(cur);
        applyRunBtn->setEnabled(true);
        addMemoHereBtn->setEnabled(true);
        origLbl->setText(trKo("원본: %1").arg(r.text));
        undoRunBtn->setEnabled(!textUndoStack.isEmpty());
    };

    QObject::connect(filterEdit, &QLineEdit::textChanged, &dlg, rebuildRunList);
    QObject::connect(runList, &QListWidget::currentRowChanged, &dlg, [&]() { syncRunPanel(); });
    auto commitCurrentRun = [&]() -> bool {
        const int idx = currentRunIdx();
        if (idx < 0 || idx >= runs.size()) return true;
        const QString newVal = runEdit->text();
        for (const QChar ch : newVal) {
            if (ch.unicode() < 32) {
                QMessageBox::information(&dlg, trKo("HWPX 편집"),
                                         trKo("텍스트에는 줄바꿈이나 제어 문자를 넣을 수 없습니다."));
                return false;
            }
        }
        const QString prevVal = textEdits.contains(idx) ? textEdits.value(idx) : runs[idx].text;
        if (newVal == prevVal) return true;
        textUndoStack.append({idx, prevVal});
        if (newVal == runs[idx].text) {
            textEdits.remove(idx);
        } else {
            textEdits.insert(idx, newVal);
        }
        undoRunBtn->setEnabled(!textUndoStack.isEmpty());
        rebuildRunList();
        updateStatus();
        return true;
    };
    QObject::connect(applyRunBtn, &QPushButton::clicked, &dlg, commitCurrentRun);
    QObject::connect(runEdit, &QLineEdit::returnPressed, &dlg, commitCurrentRun);
    QObject::connect(undoRunBtn, &QPushButton::clicked, &dlg, [&]() {
        if (textUndoStack.isEmpty()) return;
        const auto last = textUndoStack.takeLast();
        if (last.first >= 0 && last.first < runs.size()) {
            if (last.second == runs[last.first].text) {
                textEdits.remove(last.first);
            } else {
                textEdits.insert(last.first, last.second);
            }
        }
        undoRunBtn->setEnabled(!textUndoStack.isEmpty());
        rebuildRunList();
        syncRunPanel();
        updateStatus();
    });

    tabs->addTab(textTab, trKo("본문 · 표 텍스트 (%1)").arg(runs.size()));

    // --- Tab 2: Memos ---
    auto* memoTab = new QWidget(tabs);
    auto* memoLayout = new QVBoxLayout(memoTab);
    memoLayout->setContentsMargins(8, 8, 8, 8);
    memoLayout->setSpacing(8);

    auto* memoSplit = new QSplitter(Qt::Horizontal, memoTab);
    auto* memoList = new QListWidget(memoSplit);
    memoList->setMinimumWidth(260);
    auto* memoRight = new QWidget(memoSplit);
    auto* mrLayout = new QVBoxLayout(memoRight);
    mrLayout->setContentsMargins(8, 0, 0, 0);
    mrLayout->setSpacing(6);
    auto* memoMeta = new QLabel(trKo("목록에서 메모를 선택하거나 본문 탭에서 새 메모를 추가하세요."), memoRight);
    memoMeta->setProperty("role", QStringLiteral("secondary"));
    auto* memoEdit = new QPlainTextEdit(memoRight);
    memoEdit->setEnabled(false);
    auto* memoBtns = new QHBoxLayout();
    auto* applyMemoBtn = new QPushButton(trKo("메모 수정 적용"), memoRight);
    applyMemoBtn->setEnabled(false);
    auto* delMemoBtn = new QPushButton(trKo("메모 삭제"), memoRight);
    delMemoBtn->setEnabled(false);
    memoBtns->addWidget(applyMemoBtn);
    memoBtns->addWidget(delMemoBtn);
    memoBtns->addStretch(1);
    mrLayout->addWidget(memoMeta);
    mrLayout->addWidget(memoEdit, 1);
    mrLayout->addLayout(memoBtns);
    memoSplit->addWidget(memoList);
    memoSplit->addWidget(memoRight);
    memoSplit->setSizes({300, 500});
    memoLayout->addWidget(memoSplit, 1);

    auto updateMemoTabTitle = [&]() {
        int activeCount = 0;
        for (const auto& m : memos) {
            if (!memoDeletes.contains(m.index)) ++activeCount;
        }
        activeCount += memoAdds.size();
        tabs->setTabText(1, trKo("메모 (%1)").arg(activeCount));
    };

    auto syncMemoPanel = [&]() {
        auto* it = memoList->currentItem();
        if (!it) {
            memoEdit->clear();
            memoEdit->setEnabled(false);
            applyMemoBtn->setEnabled(false);
            delMemoBtn->setEnabled(false);
            return;
        }
        const bool isNew = it->data(Qt::UserRole + 1).toBool();
        const int idx = it->data(Qt::UserRole).toInt();
        if (isNew && idx >= 0 && idx < memoAdds.size()) {
            memoMeta->setText(trKo("새 메모 · %1").arg(memoAdds[idx].author));
            memoEdit->setPlainText(memoAdds[idx].text);
            memoEdit->setEnabled(true);
            applyMemoBtn->setEnabled(true);
            delMemoBtn->setEnabled(true);
            delMemoBtn->setText(trKo("추가 취소"));
        } else if (!isNew && idx >= 0 && idx < memos.size()) {
            const auto& m = memos[idx];
            const bool deleted = memoDeletes.contains(m.index);
            memoMeta->setText(QStringLiteral("%1 · %2").arg(m.section, m.author.isEmpty() ? trKo("작성자 없음") : m.author));
            memoEdit->setPlainText(memoEdits.contains(m.index) ? memoEdits.value(m.index) : m.text);
            memoEdit->setEnabled(m.editable && !deleted);
            applyMemoBtn->setEnabled(m.editable && !deleted);
            delMemoBtn->setEnabled(m.editable);
            delMemoBtn->setText(deleted ? trKo("삭제 복구") : trKo("메모 삭제"));
        }
    };

    auto rebuildMemoList = [&]() {
        const int prevRow = memoList->currentRow();
        const bool hasPrev = (memoList->currentItem() != nullptr);
        const bool prevIsNew = hasPrev && memoList->currentItem()->data(Qt::UserRole + 1).toBool();
        const int prevIdx = hasPrev ? memoList->currentItem()->data(Qt::UserRole).toInt() : -1;
        memoList->blockSignals(true);
        memoList->clear();
        int restoreRow = -1;
        for (const auto& m : memos) {
            const bool deleted = memoDeletes.contains(m.index);
            const QString cur = memoEdits.contains(m.index) ? memoEdits.value(m.index) : m.text;
            const QString prefix = deleted ? trKo("[삭제됨] ")
                                           : (memoEdits.contains(m.index) ? QStringLiteral("* ") : QString());
            auto* item = new QListWidgetItem(
                prefix + QStringLiteral("%1: %2").arg(m.author.isEmpty() ? trKo("작성자 없음") : m.author,
                                                      cur.left(50).replace(QLatin1Char('\n'), QLatin1Char(' '))));
            item->setData(Qt::UserRole, m.index);
            item->setData(Qt::UserRole + 1, false);
            memoList->addItem(item);
            if (hasPrev && !prevIsNew && m.index == prevIdx) restoreRow = memoList->count() - 1;
        }
        for (int i = 0; i < memoAdds.size(); ++i) {
            const auto& ma = memoAdds[i];
            auto* item = new QListWidgetItem(
                trKo("[새 메모] %1: %2").arg(ma.author, ma.text.left(50).replace(QLatin1Char('\n'), QLatin1Char(' '))));
            item->setData(Qt::UserRole, i);
            item->setData(Qt::UserRole + 1, true);
            memoList->addItem(item);
            if (hasPrev && prevIsNew && i == prevIdx) restoreRow = memoList->count() - 1;
        }
        if (restoreRow < 0 && prevRow >= 0 && memoList->count() > 0) {
            restoreRow = std::min(prevRow, memoList->count() - 1);
        }
        if (restoreRow >= 0) {
            memoList->setCurrentRow(restoreRow);
        }
        memoList->blockSignals(false);
        syncMemoPanel();
        updateMemoTabTitle();
    };

    QObject::connect(memoList, &QListWidget::currentRowChanged, &dlg, [&](int) { syncMemoPanel(); });

    auto commitCurrentMemo = [&]() {
        auto* it = memoList->currentItem();
        if (!it) return;
        const bool isNew = it->data(Qt::UserRole + 1).toBool();
        const int idx = it->data(Qt::UserRole).toInt();
        const QString val = memoEdit->toPlainText();
        if (isNew && idx >= 0 && idx < memoAdds.size()) {
            if (memoAdds[idx].text == val) return;
            memoAdds[idx].text = val;
        } else if (!isNew && idx >= 0 && idx < memos.size()) {
            if (!memos[idx].editable || memoDeletes.contains(idx)) return;
            const QString prevVal = memoEdits.contains(idx) ? memoEdits.value(idx) : memos[idx].text;
            if (val == prevVal) return;
            if (val == memos[idx].text) memoEdits.remove(idx);
            else memoEdits.insert(idx, val);
        } else {
            return;
        }
        rebuildMemoList();
        updateStatus();
    };
    QObject::connect(applyMemoBtn, &QPushButton::clicked, &dlg, commitCurrentMemo);

    QObject::connect(delMemoBtn, &QPushButton::clicked, &dlg, [&]() {
        auto* it = memoList->currentItem();
        if (!it) return;
        const bool isNew = it->data(Qt::UserRole + 1).toBool();
        const int idx = it->data(Qt::UserRole).toInt();
        if (isNew && idx >= 0 && idx < memoAdds.size()) {
            memoAdds.removeAt(idx);
        } else if (!isNew && idx >= 0 && idx < memos.size()) {
            if (memoDeletes.contains(idx)) memoDeletes.remove(idx);
            else memoDeletes.insert(idx);
        }
        rebuildMemoList();
        updateStatus();
    });

    QObject::connect(addMemoHereBtn, &QPushButton::clicked, &dlg, [&]() {
        const int idx = currentRunIdx();
        if (idx < 0 || idx >= runs.size()) return;
        QDialog md(&dlg);
        md.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        md.setWindowTitle(trKo("새 메모 추가"));
        md.resize(400, 240);
        applyWindowDarkTitleBar(&md, darkTheme);
        auto* ml = new QVBoxLayout(&md);
        auto* authorEdit = new QLineEdit(QStringLiteral("Leaflet"), &md);
        auto* bodyEdit = new QPlainTextEdit(&md);
        bodyEdit->setPlaceholderText(trKo("메모 내용을 입력하세요"));
        ml->addWidget(new QLabel(trKo("작성자"), &md));
        ml->addWidget(authorEdit);
        ml->addWidget(new QLabel(trKo("내용"), &md));
        ml->addWidget(bodyEdit, 1);
        auto* mbb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &md);
        QObject::connect(mbb, &QDialogButtonBox::accepted, &md, &QDialog::accept);
        QObject::connect(mbb, &QDialogButtonBox::rejected, &md, &QDialog::reject);
        ml->addWidget(mbb);
        if (md.exec() != QDialog::Accepted || bodyEdit->toPlainText().trimmed().isEmpty()) return;
        memoAdds.append({idx, authorEdit->text().trimmed().isEmpty() ? QStringLiteral("Leaflet") : authorEdit->text().trimmed(),
                         bodyEdit->toPlainText()});
        rebuildMemoList();
        updateStatus();
        tabs->setCurrentWidget(memoTab);
    });

    tabs->addTab(memoTab, trKo("메모 (%1)").arg(memos.size()));
    root->addWidget(tabs, 1);

    rebuildRunList();
    rebuildMemoList();

    auto* footer = new QHBoxLayout();
    footer->addWidget(statusLbl, 1);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
    if (auto* saveBtn = bb->button(QDialogButtonBox::Save)) {
        saveBtn->setText(trKo("HWPX 저장"));
        saveBtn->setProperty("accent", true);
    }
    if (auto* cancelBtn = bb->button(QDialogButtonBox::Cancel)) {
        cancelBtn->setText(trKo("닫기"));
    }
    footer->addWidget(bb);
    root->addLayout(footer);

    bool saved = false;
    auto hasUnsavedEdits = [&]() -> bool {
        if (saved) return false;
        if (!textEdits.isEmpty() || !memoEdits.isEmpty() || !memoDeletes.isEmpty() || !memoAdds.isEmpty()) {
            return true;
        }
        const int rIdx = currentRunIdx();
        if (rIdx >= 0 && rIdx < runs.size() && runEdit->isEnabled() && runEdit->text() != runs[rIdx].text) {
            return true;
        }
        if (auto* it = memoList->currentItem(); it && memoEdit->isEnabled()) {
            const bool isNew = it->data(Qt::UserRole + 1).toBool();
            const int mIdx = it->data(Qt::UserRole).toInt();
            if (isNew && mIdx >= 0 && mIdx < memoAdds.size() && memoEdit->toPlainText() != memoAdds[mIdx].text) {
                return true;
            }
            if (!isNew && mIdx >= 0 && mIdx < memos.size() && memoEdit->toPlainText() != memos[mIdx].text) {
                return true;
            }
        }
        return false;
    };
    auto confirmDiscardClose = [&]() -> bool {
        if (!hasUnsavedEdits()) return true;
        return QMessageBox::question(
                   &dlg,
                   trKo("HWPX 편집"),
                   trKo("저장하지 않은 변경 사항이 있습니다.\n변경 사항을 버리고 닫을까요?"),
                   QMessageBox::Yes | QMessageBox::No,
                   QMessageBox::No) == QMessageBox::Yes;
    };
    struct HwpxCloseGuard : public QObject {
        std::function<bool()> allowClose;
        explicit HwpxCloseGuard(QObject* p, std::function<bool()> fn) : QObject(p), allowClose(std::move(fn)) {}
        bool eventFilter(QObject*, QEvent* ev) override {
            if (ev->type() == QEvent::Close && allowClose && !allowClose()) {
                ev->ignore();
                return true;
            }
            return false;
        }
    };
    dlg.installEventFilter(new HwpxCloseGuard(&dlg, confirmDiscardClose));
    QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, [&]() {
        if (confirmDiscardClose()) {
            dlg.reject();
        }
    });
    QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (!commitCurrentRun()) return;
        commitCurrentMemo();
        if (textEdits.isEmpty() && memoEdits.isEmpty() && memoDeletes.isEmpty() && memoAdds.isEmpty()) {
            dlg.reject();
            return;
        }
        QJsonArray tArr;
        for (auto it = textEdits.constBegin(); it != textEdits.constEnd(); ++it) {
            tArr.append(QJsonObject{{QStringLiteral("index"), it.key()}, {QStringLiteral("text"), it.value()}});
        }
        QJsonArray mArr;
        for (auto it = memoEdits.constBegin(); it != memoEdits.constEnd(); ++it) {
            if (memoDeletes.contains(it.key())) continue;
            mArr.append(QJsonObject{{QStringLiteral("index"), it.key()}, {QStringLiteral("text"), it.value()}});
        }
        QJsonArray dArr;
        for (const int di : memoDeletes) dArr.append(di);
        QJsonArray aArr;
        for (const auto& ma : memoAdds) {
            aArr.append(QJsonObject{
                {QStringLiteral("run_index"), ma.runIndex},
                {QStringLiteral("author"), ma.author},
                {QStringLiteral("text"), ma.text},
            });
        }
        QJsonObject saveReply;
        QString saveErr;
        if (!runEditorWorkerSync(
                &dlg,
                QJsonObject{
                    {QStringLiteral("tool"), QStringLiteral("hwpx_save")},
                    {QStringLiteral("source"), hwpxPath},
                    {QStringLiteral("text_edits"), tArr},
                    {QStringLiteral("memo_edits"), mArr},
                    {QStringLiteral("memo_deletes"), dArr},
                    {QStringLiteral("memo_adds"), aArr},
                },
                &saveReply,
                &saveErr,
                60000)) {
            QMessageBox::warning(&dlg, trKo("HWPX 저장 실패"), saveErr);
            return;
        }
        saved = true;
        dlg.accept();
    });

    dlg.exec();
    return saved;
}
