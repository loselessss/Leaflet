"""Regression tests verifying native shell parity, i18n, search OCR offer, sidecar autosave, and policy guards."""

import ctypes
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import pymupdf


ROOT = Path(__file__).resolve().parents[1]
QT_SHELL_EXE = ROOT / "native" / "bin" / "qt_shell" / "leaflet-qt.exe"


def _parse_last_json_line(stdout: str) -> dict:
    for line in reversed(stdout.splitlines()):
        s = line.strip()
        if s.startswith("{") and s.endswith("}"):
            return json.loads(s)
    raise AssertionError(f"No JSON line in stdout:\n{stdout}")


@unittest.skipUnless(os.name == "nt", "Windows native shell tests")
class NativeUiParityTests(unittest.TestCase):
    def setUp(self):
        if not QT_SHELL_EXE.is_file():
            self.skipTest("leaflet-qt.exe is not built")
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.settings_path = self.root / "settings.json"

        self.pdf_path = self.root / "parity_sample.pdf"
        with pymupdf.open() as doc:
            p0 = doc.new_page(width=400, height=560)
            p0.insert_text((40, 80), "Hello Parity Page 1")
            p1 = doc.new_page(width=400, height=560)
            for idx in range(30):
                p1.insert_text((40, 40 + idx * 16), "Unique Target Page 2")
            doc.save(self.pdf_path)

        self.scan_pdf_path = self.root / "scan_only.pdf"
        with pymupdf.open() as doc:
            p = doc.new_page(width=400, height=560)
            p.draw_rect((40, 40, 360, 520), color=(0.2, 0.2, 0.2), fill=(0.95, 0.95, 0.95))
            doc.save(self.scan_pdf_path)

    def _run_shell(self, args: list[str], *, ui_lang: str) -> dict:
        env = os.environ.copy()
        env.pop("QT_QPA_PLATFORM", None)
        env["LEAFLET_SMOKE_SETTINGS"] = str(self.settings_path)
        env["SPDF_UI_LANGUAGE"] = ui_lang
        env["PYTHONUTF8"] = "1"
        env["PYTHONIOENCODING"] = "utf-8"
        proc = subprocess.run(
            [str(QT_SHELL_EXE), *args],
            cwd=ROOT,
            env=env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=60,
        )
        self.assertEqual(
            proc.returncode, 0,
            f"Exit {proc.returncode}\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}",
        )
        return _parse_last_json_line(proc.stdout)

    def test_parity_smoke_korean_and_all_features(self):
        data = self._run_shell(
            ["--smoke-parity", str(self.pdf_path), "--scan-pdf", str(self.scan_pdf_path)],
            ui_lang="ko",
        )
        self.assertTrue(data.get("ok"), data)
        self.assertEqual(data["pages"], 2)

        # i18n (Korean)
        self.assertEqual(data["uiLanguage"], "ko")
        self.assertEqual(data["qtSaveButton"], "저장")
        self.assertEqual(data["duplicateMenuActionPtrs"], [])
        self.assertEqual(data["duplicateMenuShortcuts"], [])
        self.assertEqual(data["duplicateMenuLabels"], [])

        # Live renderer switch & cache settings
        self.assertTrue(data["rendererSwitchedToCpu"])
        self.assertTrue(data["rendererSwitchedBack"])
        self.assertEqual(data["renderCacheMbApplied"], 512)
        self.assertTrue(data["cacheMenuPresent"])

        # Appearance & document night
        self.assertTrue(data["appearanceDarkDoc"])
        self.assertTrue(data["appearanceDarkUiOnly"])
        self.assertTrue(data["appearanceLight"])

        # Navigation history, view rotation & reopen closed tab
        self.assertEqual(data["pageAfterJump"], 1)
        self.assertEqual(data["pageAfterBack"], 0)
        self.assertEqual(data["pageAfterForward"], 1)
        self.assertEqual(data["rotationAfterCw"], 90)
        self.assertEqual(data["tabsAfterClose"], 0)
        self.assertEqual(data["tabsAfterReopen"], 1)

        # Search & thumbnail filter (multi-hit on single page)
        self.assertGreaterEqual(data["searchHitCount"], 25)
        self.assertEqual(data["searchCurrentPage"], 1)
        self.assertEqual(data["filteredThumbCount"], 1)
        self.assertGreaterEqual(data["renderedFilteredThumbs"], 1)
        self.assertEqual(data["unfilteredThumbCount"], 2)

        # Scanned PDF OCR offer banner
        self.assertTrue(data["scanOcrOfferVisible"])

        # Annotation sidecar autosave (non-modifying original PDF)
        self.assertTrue(data["sidecarExists"])
        self.assertTrue(data["sidecarValid"])
        self.assertTrue(data["originalPdfUnchanged"])
        self.assertFalse(data["unsavedAfterSidecar"])
        self.assertTrue(data["sidecarRestoredOnReopen"])

        sidecar_path = Path(str(self.pdf_path) + ".spdf-annotations.json")
        self.assertTrue(sidecar_path.is_file())
        payload = json.loads(sidecar_path.read_text(encoding="utf-8"))
        self.assertEqual(payload.get("format"), "spdf-annotations")
        self.assertEqual(payload.get("version"), 1)
        self.assertTrue(payload.get("operations"))

    def test_parity_smoke_english_translation(self):
        data = self._run_shell(["--smoke-parity", str(self.pdf_path)], ui_lang="en")
        self.assertTrue(data.get("ok"), data)
        self.assertEqual(data["uiLanguage"], "en")
        self.assertEqual(data["trFileMenu"], "&File")
        self.assertEqual(data["trEditMenu"], "&Edit")
        self.assertEqual(data["trViewMenu"], "&View")
        self.assertEqual(data["trHelpMenu"], "&Help")
        self.assertEqual(data["menuBarFirst"], "&File")

    def test_embedded_readonly_blocks_editor_and_updater(self):
        data = self._run_shell(
            ["--embedded", "--read-only", "--smoke", str(self.pdf_path)],
            ui_lang="ko",
        )
        self.assertTrue(data.get("ok"), data)
        self.assertTrue(data["embedded"])
        self.assertTrue(data["readOnly"])
        self.assertFalse(data["updaterEnabled"])
        self.assertTrue(data["editorBlocked"])

    def test_pdfa_banner_and_save_wiring_present(self):
        reader_h = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.h").read_text(encoding="utf-8")
        reader_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        main_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        editor_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")
        tools_h = (ROOT / "native" / "qt_shell" / "src" / "pdf_tools_dialogs.h").read_text(encoding="utf-8")

        win_save_cpp = (ROOT / "native" / "qt_shell" / "src" / "windows_save_dialog.cpp").read_text(encoding="utf-8")
        self.assertIn("isPdfAProtected()", reader_h)
        self.assertIn("unlockPdfAEditing()", reader_h)
        self.assertIn("infoBannerActionBtn_", reader_cpp)
        self.assertIn("unlockPdfAEditing", reader_cpp)
        self.assertIn("savePdfA", win_save_cpp)
        self.assertIn("PDF/A-2b", win_save_cpp)
        self.assertIn("applySavePdfOptionsWithWorker", tools_h)
        self.assertIn("save_pdfa", tools_h)
        self.assertIn("PDF/A-2b", tools_h)

        # Slim PDF/A & mode banner + per-tab editor management + on-canvas double-click inline edit + 3-button close
        self.assertIn("setMaximumHeight(36)", reader_cpp)
        self.assertIn("QSizePolicy::Fixed", reader_cpp)
        self.assertIn("attachEditor", reader_cpp)
        self.assertIn("detachEditor", reader_cpp)
        self.assertIn("isEditing()", reader_h)
        self.assertIn("captionTabBar_->setVisible(!presentationActive_)", main_cpp)
        self.assertNotIn("activeEditor_", main_cpp)
        self.assertIn("editDoubleClickTextRequested", editor_cpp)
        self.assertIn("pageRectToCanvasRect", editor_cpp)
        self.assertIn("inlineCanvasTextEdit", editor_cpp)
        self.assertIn("inlineCanvasFormatBar", editor_cpp)
        self.assertNotIn("QDialog palette(", editor_cpp)
        self.assertIn("적용", editor_cpp)
        self.assertIn("미적용", editor_cpp)
        self.assertIn("취소", editor_cpp)

    def _load_mupdf_bridge(self):
        dll_path = ROOT / "native" / "bin" / "leaflet_mupdf_path.dll"
        if not dll_path.is_file():
            self.skipTest("leaflet_mupdf_path.dll is not built")
        mupdf_dir = Path(pymupdf.__file__).parent
        os.add_dll_directory(str(mupdf_dir))
        dll = ctypes.CDLL(str(dll_path))
        dll.leaflet_pdf_free.argtypes = [ctypes.c_void_p]
        dll.leaflet_pdf_search_page.argtypes = [
            ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p,
            ctypes.POINTER(ctypes.c_float), ctypes.c_int, ctypes.POINTER(ctypes.c_int),
        ]
        dll.leaflet_pdf_search_page.restype = ctypes.c_int
        dll.leaflet_pdf_search_open.argtypes = [ctypes.c_char_p]
        dll.leaflet_pdf_search_open.restype = ctypes.c_void_p
        dll.leaflet_pdf_search_chunk.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_int,
            ctypes.c_int, ctypes.POINTER(ctypes.c_char_p),
        ]
        dll.leaflet_pdf_search_chunk.restype = ctypes.c_int
        dll.leaflet_pdf_search_close.argtypes = [ctypes.c_void_p]
        dll.leaflet_pdf_has_permission.argtypes = [ctypes.c_char_p, ctypes.c_int]
        dll.leaflet_pdf_has_permission.restype = ctypes.c_int
        dll.leaflet_pdf_select_text.argtypes = [
            ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_float,
            ctypes.c_float, ctypes.c_float, ctypes.POINTER(ctypes.c_float),
            ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_char_p),
        ]
        dll.leaflet_pdf_select_text.restype = ctypes.c_int
        dll.leaflet_pdf_word_at.argtypes = [
            ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_float,
            ctypes.POINTER(ctypes.c_float), ctypes.POINTER(ctypes.c_char_p),
        ]
        dll.leaflet_pdf_word_at.restype = ctypes.c_int
        dll.leaflet_pdf_reading_order_text.argtypes = [
            ctypes.c_char_p, ctypes.c_int, ctypes.c_float, ctypes.c_float,
            ctypes.c_float, ctypes.c_float, ctypes.POINTER(ctypes.c_char_p),
        ]
        dll.leaflet_pdf_reading_order_text.restype = ctypes.c_int
        return dll

    def test_search_multi_hit_dll_and_real_pdfs(self):
        dll = self._load_mupdf_bridge()

        # Synthetic single-page PDF with 40 hits for the same needle.
        multi_pdf = self.root / "multi_hit.pdf"
        with pymupdf.open() as doc:
            page = doc.new_page(width=400, height=800)
            for idx in range(40):
                page.insert_text((36, 24 + idx * 18), f"alpha beta needle {idx}")
            doc.save(multi_pdf)

        targets = [multi_pdf]
        for rel in [
            ROOT / "test" / "crash" / "MENUAL (수정본)rev-01.pdf",
            ROOT / "test" / "GPU renderer" / "87TENTGO4D46HDP.gzip.PDF",
            ROOT / "test" / "GPU renderer" / "ACB 2019 포스터_신상규.pdf",
        ]:
            if rel.is_file():
                targets.append(rel)

        for target in targets:
            path_bytes = str(target).encode("utf-8")
            with self.subTest(pdf=target.name):
                h = dll.leaflet_pdf_search_open(path_bytes)
                self.assertTrue(h, f"Failed to open {target}")
                try:
                    for needle in (b"needle" if target == multi_pdf else b"a", b"1"):
                        raw = ctypes.c_char_p()
                        ok = dll.leaflet_pdf_search_chunk(h, needle, 0, 12, 1000, ctypes.byref(raw))
                        self.assertEqual(ok, 1)
                        payload = json.loads((raw.value or b"[]").decode("utf-8"))
                        if raw.value:
                            dll.leaflet_pdf_free(raw)
                        self.assertIsInstance(payload, list)
                        if target == multi_pdf and needle == b"needle":
                            self.assertEqual(len(payload), 40)
                finally:
                    dll.leaflet_pdf_search_close(h)

                buf = (ctypes.c_float * (256 * 4))()
                count = ctypes.c_int(0)
                needle_page = b"needle" if target == multi_pdf else b"a"
                ok_page = dll.leaflet_pdf_search_page(path_bytes, 0, needle_page, buf, 256, ctypes.byref(count))
                self.assertEqual(ok_page, 1)
                if target == multi_pdf:
                    self.assertEqual(count.value, 40)

    def test_copy_and_print_permissions_enforced(self):
        dll = self._load_mupdf_bridge()
        locked_pdf = self.root / "locked_perms.pdf"
        with pymupdf.open() as doc:
            page = doc.new_page(width=400, height=400)
            page.insert_text((40, 80), "Restricted Secret Text")
            doc.save(
                locked_pdf,
                encryption=pymupdf.PDF_ENCRYPT_AES_256,
                owner_pw="owner",
                user_pw="",
                permissions=0,
            )

        path_bytes = str(locked_pdf).encode("utf-8")
        self.assertEqual(dll.leaflet_pdf_has_permission(path_bytes, 0), 0)
        self.assertEqual(dll.leaflet_pdf_has_permission(path_bytes, 1), 0)

        rect_buf = (ctypes.c_float * (64 * 4))()
        rect_count = ctypes.c_int(0)
        text_ptr = ctypes.c_char_p()
        self.assertEqual(
            dll.leaflet_pdf_select_text(
                path_bytes, 0, 0.0, 0.0, 400.0, 400.0, rect_buf, 64,
                ctypes.byref(rect_count), ctypes.byref(text_ptr),
            ),
            0,
        )
        word_rect = (ctypes.c_float * 4)()
        word_ptr = ctypes.c_char_p()
        self.assertEqual(
            dll.leaflet_pdf_word_at(path_bytes, 0, 60.0, 80.0, word_rect, ctypes.byref(word_ptr)),
            0,
        )
        ro_ptr = ctypes.c_char_p()
        self.assertEqual(
            dll.leaflet_pdf_reading_order_text(path_bytes, 0, 0.0, 0.0, 0.0, 0.0, ctypes.byref(ro_ptr)),
            0,
        )

    def test_p0_reader_tools_and_inplace_edit_target_display_path_not_temp_annot(self):
        main_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        reader_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        editor_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")

        helper_idx = main_cpp.index("auto resolveUnsavedForTool")
        helper_block = main_cpp[helper_idx:helper_idx + 1200]
        self.assertIn("hasUnsavedAnnotations", helper_block)

        org_idx = main_cpp.index("pageOrganizerAct_ = toolsMenu->addAction")
        org_block = main_cpp[org_idx:org_idx + 1200]
        self.assertIn("tab->displayPath()", org_block)
        self.assertNotIn("tab->renderPdfPath()", org_block)
        self.assertIn("resolveUnsavedForTool(tab)", org_block)

        ocr_idx = main_cpp.index("fullOcrAct_ = toolsMenu->addAction")
        ocr_block = main_cpp[ocr_idx:ocr_idx + 1200]
        self.assertIn("tab->displayPath()", ocr_block)
        self.assertNotIn("tab->renderPdfPath()", ocr_block)
        self.assertIn("resolveUnsavedForTool(tab)", ocr_block)

        inplace_idx = reader_cpp.index("bool ReaderTab::applyInPlaceEdit(")
        inplace_block = reader_cpp[inplace_idx:inplace_idx + 2000]
        self.assertIn("displayPath_", inplace_block)
        self.assertNotIn('QStringLiteral("source"), renderPdfPath_', inplace_block)
        self.assertIn("reloadFromDiskPreservingView()", inplace_block)

        self.assertIn("preserve_xrefs", reader_cpp)
        self.assertIn("preserve_xrefs", editor_cpp)

    def test_p0_password_propagated_across_temp_copies_and_sync_worker(self):
        bridge_h = (ROOT / "native" / "qt_shell" / "src" / "pdf_bridge.h").read_text(encoding="utf-8")
        bridge_cpp = (ROOT / "native" / "qt_shell" / "src" / "pdf_bridge.cpp").read_text(encoding="utf-8")
        tools_h = (ROOT / "native" / "qt_shell" / "src" / "pdf_tools_dialogs.h").read_text(encoding="utf-8")
        editor_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")
        org_h = (ROOT / "native" / "qt_shell" / "src" / "page_organizer_dialog.h").read_text(encoding="utf-8")
        reader_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")

        self.assertIn("propagatePassword", bridge_h)
        self.assertIn("PdfBridge::propagatePassword", bridge_cpp)
        sync_idx = tools_h.index("inline bool runEditorWorkerSync(")
        sync_block = tools_h[sync_idx:sync_idx + 1200]
        self.assertIn("passwordFor", sync_block)
        merge_idx = tools_h.index("inline QString showMergePdfsDialog(")
        merge_block = tools_h[merge_idx:merge_idx + 3500]
        self.assertIn('"passwords"', merge_block)
        self.assertIn("propagatePassword", editor_cpp)
        self.assertIn("propagatePassword", org_h)
        self.assertIn("propagatePassword", reader_cpp)

    def test_p0_editor_organizer_rebase_fallback_and_recovery_cleanup(self):
        editor_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")
        org_idx = editor_cpp.index("void openPageOrganizer()")
        org_block = editor_cpp[org_idx:org_idx + 1100]
        self.assertIn("QFile::remove(recoveryPath)", org_block)

        save_idx = editor_cpp.index("bool saveInPlace()")
        save_block = editor_cpp[save_idx:save_idx + 2200]
        self.assertIn("organizerBaselineDirty", save_block)
        self.assertIn("sourceCopy", save_block)

    def test_p0_page_organizer_deferred_internal_drag_no_rowsMoved_clear(self):
        org_h = (ROOT / "native" / "qt_shell" / "src" / "page_organizer_dialog.h").read_text(encoding="utf-8")
        self.assertNotIn("QAbstractItemModel::rowsMoved", org_h)
        self.assertIn("onInternalReorderRequested", org_h)
        self.assertIn("event->source() == this", org_h)
        self.assertIn("QTimer::singleShot(0", org_h)

    def test_p0_hwpx_dialog_flushes_pending_edits_and_reader_reloads_hwpx(self):
        hwpx_cpp = (ROOT / "native" / "qt_shell" / "src" / "hwpx_editor_dialog.cpp").read_text(encoding="utf-8")
        reader_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")

        acc_idx = hwpx_cpp.index("QObject::connect(bb, &QDialogButtonBox::accepted")
        acc_block = hwpx_cpp[acc_idx:acc_idx + 600]
        self.assertIn("commitCurrentRun()", acc_block)
        self.assertIn("commitCurrentMemo()", acc_block)

        reload_idx = reader_cpp.index("void ReaderTab::reloadFromDiskPreservingView()")
        reload_block = reader_cpp[reload_idx:reload_idx + 700]
        self.assertIn("startHwpxConversion(displayPath_", reload_block)

        conv_idx = reader_cpp.index("bool ReaderTab::startHwpxConversion(")
        conv_block = reader_cpp[conv_idx:conv_idx + 1200]
        self.assertIn("nextDir", conv_block)

    def test_p0_embedded_editor_disables_reader_shortcuts_and_scopes_editor_shortcuts(self):
        mw_h = (ROOT / "native" / "qt_shell" / "src" / "main_window.h").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        ed_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")

        self.assertIn("void setReaderActionsForEditorMode(bool inEditor);", mw_h)
        self.assertIn("QShortcut* escShortcut_ = nullptr;", mw_h)

        sync_idx = mw_cpp.index("void MainWindow::syncToolbar()")
        sync_head = mw_cpp[sync_idx:sync_idx + 1400]
        early_ret_idx = sync_head.index("if (inEditor)")
        self.assertIn("setReaderActionsForEditorMode(inEditor);", sync_head[:early_ret_idx])
        self.assertIn("escShortcut_->setEnabled(!inEditor)", mw_cpp)
        self.assertIn("tab->embeddedEditor()->isAncestorOf(QApplication::focusWidget())", sync_head)

        helper_idx = mw_cpp.index("void MainWindow::setReaderActionsForEditorMode(bool inEditor)")
        helper_block = mw_cpp[helper_idx:helper_idx + 2600]
        for act in (
            "closeTabAct_",
            "nextAct_",
            "prevAct_",
            "searchAct_",
            "highlightAct_",
            "noteAct_",
            "addBookmarkAct_",
            "signStampAct_",
            "annotSaveAct_",
            "annotUndoAct_",
            "annotRedoAct_",
            "zoomInAct_",
            "zoomOutAct_",
            "fitWidthAct_",
            "fitPageAct_",
            "actualSizeAct_",
            "rotateCcwAct_",
            "rotateCwAct_",
            "sidebarCycleAct_",
            "pageOrganizerAct_",
            "fullOcrAct_",
            "escShortcut_",
        ):
            self.assertIn(act, helper_block, f"Missing {act} in setReaderActionsForEditorMode")

        for act in (
            "saveAct",
            "saveAsAct",
            "undoAct",
            "redoAct",
            "sidebarAct",
            "zoomInAct",
            "zoomOutAct",
            "fitWidthAct",
            "fitPageAct",
            "actualSizeAct",
            "rotateCcwAct",
            "rotateCwAct",
        ):
            self.assertIn(
                f"{act}->setShortcutContext(Qt::WidgetWithChildrenShortcut);",
                ed_cpp,
                f"Missing WidgetWithChildrenShortcut for {act} in native_editor.cpp",
            )

    def test_p0_gui_thread_avoids_blocking_pdfbridge_on_hover_annots_print_and_sync_worker(self):
        canvas_h = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.h").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        annot_h = (ROOT / "native" / "qt_shell" / "src" / "annotation_dialog.h").read_text(encoding="utf-8")
        print_cpp = (ROOT / "native" / "qt_shell" / "src" / "print_dialog.cpp").read_text(encoding="utf-8")
        tools_h = (ROOT / "native" / "qt_shell" / "src" / "pdf_tools_dialogs.h").read_text(encoding="utf-8")

        self.assertIn("pendingLinkPages_", canvas_h)
        self.assertIn("linkLoadGen_", canvas_h)
        self.assertIn("bool syncFallback = false", canvas_h)
        links_idx = canvas_cpp.index("Dx12Canvas::linksForPage(")
        links_block = canvas_cpp[links_idx:links_idx + 1400]
        self.assertIn("QThreadPool::globalInstance()->start(", links_block)
        self.assertIn("linkAtViewportPos(event->position(), lp, link, true)", canvas_cpp)

        self.assertIn("loadGen_", annot_h)
        self.assertIn("chunkInFlight_", annot_h)
        chunk_idx = annot_h.index("void loadNextChunk()")
        chunk_block = annot_h[chunk_idx:chunk_idx + 1600]
        self.assertIn("QThreadPool::globalInstance()->start(", chunk_block)
        self.assertIn("QMetaObject::invokeMethod(", chunk_block)

        paint_idx = print_cpp.index("auto paintDocument =")
        paint_block = print_cpp[paint_idx:paint_idx + 5500]
        self.assertIn("QThreadPool::globalInstance()->start(", paint_block)
        self.assertIn("QPointer<QEventLoop>", paint_block)
        self.assertIn("targetPrinter->abort();", paint_block)

        sync_idx = tools_h.index("inline bool runEditorWorkerSync(")
        sync_block = tools_h[sync_idx:sync_idx + 2200]
        self.assertIn("QEventLoop::ExcludeUserInputEvents", sync_block)
        self.assertIn("QTimer", sync_block)
        self.assertNotIn("proc.waitForFinished(timeoutMs)", sync_block)

    def test_p1_group_a_save_options_inline_ocr_objects_forms_sig_and_hwpx(self):
        tools_h = (ROOT / "native" / "qt_shell" / "src" / "pdf_tools_dialogs.h").read_text(encoding="utf-8")
        ed_h = (ROOT / "native" / "qt_shell" / "src" / "native_editor.h").read_text(encoding="utf-8")
        ed_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        ocr_cpp = (ROOT / "native" / "qt_shell" / "src" / "ocr_dialog.cpp").read_text(encoding="utf-8")
        org_h = (ROOT / "native" / "qt_shell" / "src" / "page_organizer_dialog.h").read_text(encoding="utf-8")
        form_cpp = (ROOT / "native" / "qt_shell" / "src" / "form_popup.cpp").read_text(encoding="utf-8")
        sig_cpp = (ROOT / "native" / "qt_shell" / "src" / "signature_dialog.cpp").read_text(encoding="utf-8")
        hwpx_cpp = (ROOT / "native" / "qt_shell" / "src" / "hwpx_editor_dialog.cpp").read_text(encoding="utf-8")

        # 1. Save options illustrator_compatible + overwrite guards.
        self.assertIn('req.insert(QStringLiteral("illustrator_compatible"), rmAi->isChecked());', tools_h)
        self.assertIn("isSameFilePath(dest, basePath)", tools_h)

        # 2. Editor inline tracking, batch OCR, objects, saveAs, busy guards, deferred close.
        self.assertIn("bool requestClose(bool deferCleanup = false);", ed_h)
        self.assertIn("void finalizeClose();", ed_h)
        self.assertIn("inlineInitialSize", ed_cpp)
        self.assertIn("inlineInitialColor", ed_cpp)
        self.assertIn("inlineColorModified", ed_cpp)
        ocr_idx = ed_cpp.index("fullOcrAct = new QAction")
        self.assertIn('"batch"', ed_cpp[ocr_idx:ocr_idx + 800])
        save_as_idx = ed_cpp.index("void saveAs()")
        save_as_block = ed_cpp[save_as_idx:save_as_idx + 1200]
        self.assertNotIn("dirty = false;", save_as_block)
        self.assertNotIn("QFile::remove(recoveryPath);", save_as_block)
        self.assertIn("if (busy) return;", ed_cpp[ed_cpp.index("void applySingleOp("):ed_cpp.index("void applySingleOp(") + 200])
        self.assertIn("if (busy) return;", ed_cpp[ed_cpp.index("void applyBatchFromSource("):ed_cpp.index("void applyBatchFromSource(") + 200])
        self.assertIn("if (busy) return;", ed_cpp[ed_cpp.index("void jumpToCursor("):ed_cpp.index("void jumpToCursor(") + 200])
        self.assertIn("if (busy) return;", save_as_block[:150])
        self.assertIn("if (busy) return;", ed_cpp[ed_cpp.index("void refreshEditorObjects()"):ed_cpp.index("void refreshEditorObjects()") + 200])
        add_rect_idx = ed_cpp.index("addRectObjAct = new QAction")
        self.assertIn("refreshEditorObjects();", ed_cpp[add_rect_idx:add_rect_idx + 1400])
        arr_idx = canvas_cpp.index("editOverlayMode_ == EditOverlayMode::ArrangeObjects && pageIdx")
        self.assertIn("currentPage_ = pageIdx;", canvas_cpp[arr_idx:arr_idx + 600])
        close_idx = mw_cpp.index("void MainWindow::closeEvent(")
        close_block = mw_cpp[close_idx:close_idx + 2800]
        self.assertIn("requestClose(true)", close_block)
        self.assertIn("finalizeClose()", close_block)

        # 3. OCR dialog pre-check, shared_ptr buffers, stderr capture, finished kill guard.
        self.assertIn('"edit_restriction"', ocr_cpp)
        self.assertNotIn("new QByteArray()", ocr_cpp)
        self.assertNotIn("new QJsonArray()", ocr_cpp)
        self.assertIn("readyReadStandardError", ocr_cpp)
        self.assertIn("QDialog::finished", ocr_cpp)

        # 4. Page organizer removes standalone Save As button and keeps unsaved close confirm.
        self.assertNotIn("saveAsBtn", org_h)
        self.assertIn("저장하지 않은 변경 사항이 있습니다.", org_h)

        # 5. Form popup multiselect, editable combo commit, multiline maxLen, hide before commit.
        self.assertIn("QAbstractItemView::MultiSelection", form_cpp)
        self.assertIn('"values"', form_cpp)
        self.assertIn("safePopup->hide();", form_cpp)
        self.assertIn("widget.maxLen", form_cpp[form_cpp.index("widget.multiline"):form_cpp.index("widget.multiline") + 1600])
        combo_idx = form_cpp.index('widget.type == QLatin1String("combobox")')
        self.assertIn("onCloseCommit", form_cpp[combo_idx:combo_idx + 1700])

        # 6. Signature pad stroke and image pick clear library selection.
        self.assertIn("onStrokeStarted", sig_cpp)
        self.assertIn("clearLibrarySelection()", sig_cpp)

        # 7. HWPX memo list selection restore, dynamic tab count, and dirty close confirm.
        self.assertIn("updateMemoTabTitle()", hwpx_cpp)
        self.assertIn("저장하지 않은 변경 사항이 있습니다.", hwpx_cpp)

    def test_p1_group_b_reader_canvas_rotation_zoom_bookmarks_and_memory(self):
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        canvas_h = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.h").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        reader_h = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.h").read_text(encoding="utf-8")
        reader_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")

        # 1. main_window: Esc cancels overlays/note placement, PageUp/Down not WindowShortcut,
        # Ctrl+Tab exits presentation, annotManagerAct_ readable on read-only/PDF-A.
        esc_idx = mw_cpp.index("escShortcut_ = new QShortcut")
        esc_block = mw_cpp[esc_idx:esc_idx + 1200]
        self.assertIn("editOverlayMode()", esc_block)
        self.assertIn("isNotePlacementMode()", esc_block)
        self.assertNotIn("nextAct_->setShortcut(QKeySequence(Qt::Key_PageDown));", mw_cpp)
        self.assertNotIn("prevAct_->setShortcut(QKeySequence(Qt::Key_PageUp));", mw_cpp)
        tab_sc_idx = mw_cpp.index("nextTabSc = new QShortcut")
        self.assertIn("presentationActive_", mw_cpp[tab_sc_idx:tab_sc_idx + 900])
        self.assertIn("annotManagerAct_->setEnabled(", mw_cpp)
        am_idx = mw_cpp.index("if (annotManagerAct_) {")
        self.assertIn('endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive)', mw_cpp[am_idx:am_idx + 240])

        # 2. dx12_canvas: signals, focusOutEvent, wheel accum, two-page tie, setZoom layout anchor,
        # scroll emits viewportFractionChanged, snap guide endpoints, union reading order, prefetch scale 1.0.
        self.assertIn("void viewRotationChanged(int degrees);", canvas_h)
        self.assertIn("void focusOutEvent(QFocusEvent* event) override;", canvas_h)
        self.assertIn("singlePageWheelAccum_", canvas_h)
        self.assertIn("twoPageMode_ && r.index == currentPage_", canvas_cpp)
        zoom_idx = canvas_cpp.index("void Dx12Canvas::setZoom(")
        self.assertIn("computeLayout()", canvas_cpp[zoom_idx:zoom_idx + 1400])
        scrolly_idx = canvas_cpp.index("void Dx12Canvas::setScrollY(")
        self.assertIn("viewportFractionChanged", canvas_cpp[scrolly_idx:scrolly_idx + 450])
        self.assertIn("void Dx12Canvas::focusOutEvent(", canvas_cpp)
        self.assertIn("std::abs(singlePageWheelAccum_) >= 120.0", canvas_cpp)
        self.assertIn("emit viewRotationChanged(viewRotation_);", canvas_cpp)
        snap_idx = canvas_cpp.index("for (const auto& g : snapGuides_)")
        self.assertIn("std::min(p0.x(), p1.x())", canvas_cpp[snap_idx:snap_idx + 700])
        ro_idx = canvas_cpp.index("void Dx12Canvas::copyReadingOrderSelection()")
        self.assertIn("selUnion", canvas_cpp[ro_idx:ro_idx + 1200])
        self.assertIn("requestGpuPage(primary + 1, 1.0, false);", canvas_cpp)

        # 3. reader_tab: rotation sync, unrotated thumb hit boxes, sibling subtree swap,
        # single hwpx watcher, thumb LRU 48MB cap, old annot cleanup, reload search/history,
        # OCR banner checks editRestrictionReason/isPdfAProtected, hwpx applyViewState.
        self.assertIn("kMaxThumbCacheBytes", reader_h)
        self.assertIn("thumbLruOrder_", reader_h)
        self.assertIn("thumbCacheBytes_", reader_h)
        self.assertIn("viewRotationChanged", reader_cpp)
        self.assertIn("if (!hwpxWatcher_)", reader_cpp)
        self.assertIn("removePaths(hwpxWatcher_->files())", reader_cpp)
        self.assertIn("prevWorking", reader_cpp)
        self.assertIn("siblingIdx", reader_cpp)
        self.assertIn("subtreeRange", reader_cpp)
        self.assertIn("isPdfAProtected()", reader_cpp[reader_cpp.index("if (searchOcrBanner_) {"):reader_cpp.index("if (searchOcrBanner_) {") + 350])
        reload_idx = reader_cpp.index("void ReaderTab::reloadFromDiskPreservingView()")
        self.assertIn("navHistory_", reader_cpp[reload_idx:reload_idx + 4200])
        self.assertIn("runSearch();", reader_cpp[reload_idx:reload_idx + 4200])
        av_idx = reader_cpp.index("void ReaderTab::applyViewState(")
        self.assertIn("hwpxSavedView_", reader_cpp[av_idx:av_idx + 350])

    def test_p1_group_c_shell_updater_settings_i18n_ipc_home_workers_and_embedded(self):
        i18n_h = (ROOT / "native" / "qt_shell" / "src" / "i18n.h").read_text(encoding="utf-8")
        settings_cpp = (ROOT / "native" / "qt_shell" / "src" / "settings_store.cpp").read_text(encoding="utf-8")
        updater_cpp = (ROOT / "native" / "qt_shell" / "src" / "updater.cpp").read_text(encoding="utf-8")
        dialogs_cpp = (ROOT / "native" / "qt_shell" / "src" / "app_dialogs.cpp").read_text(encoding="utf-8")
        home_h = (ROOT / "native" / "qt_shell" / "src" / "home_page.h").read_text(encoding="utf-8")
        home_cpp = (ROOT / "native" / "qt_shell" / "src" / "home_page.cpp").read_text(encoding="utf-8")
        main_cpp = (ROOT / "native" / "qt_shell" / "src" / "main.cpp").read_text(encoding="utf-8")
        mw_h = (ROOT / "native" / "qt_shell" / "src" / "main_window.h").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        reader_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        raster_cpp = (ROOT / "native" / "qt_shell" / "src" / "raster_pool.cpp").read_text(encoding="utf-8")
        scene_cpp = (ROOT / "native" / "qt_shell" / "src" / "scene_service.cpp").read_text(encoding="utf-8")

        # 1. OCR worker i18n lookup includes parent _internal and 4-level parent.
        self.assertIn("../_internal/pdfeditor/catalogs/leaflet_en.qm", i18n_h)
        self.assertIn("../../../../pdfeditor/catalogs/leaflet_en.qm", i18n_h)

        # 2. Settings, updater language, disk cache 256/512, Preferences label, home cache prune.
        self.assertIn("HKEY_CURRENT_USER\\\\Software\\\\sPDF", settings_cpp)
        self.assertIn("HKEY_LOCAL_MACHINE\\\\Software\\\\sPDF", settings_cpp)
        self.assertIn("v == 256 || v == 512", settings_cpp)
        upd_idx = updater_cpp.index("QString resolveEffectiveUpdateLanguage(")
        upd_block = updater_cpp[upd_idx:upd_idx + 700]
        self.assertIn("SPDF_UI_LANGUAGE", upd_block)
        self.assertNotIn(".spdf.json", upd_block)
        self.assertIn('perfForm->addRow(trKo("디스크 캐시"), diskCacheCombo);', dialogs_cpp)
        self.assertIn("pruneHomePreviewCache", home_cpp)

        # 3. Updater multi-process & interactive cancel safety.
        self.assertIn("hasOtherLeafletProcess()", mw_cpp)
        self.assertIn("confirmUnsavedBeforeClosing()", mw_h)
        upd_dlg_idx = mw_cpp.index("void MainWindow::presentUpdateDialog(")
        upd_dlg_block = mw_cpp[upd_dlg_idx:upd_dlg_idx + 1400]
        self.assertIn("confirmUnsavedBeforeClosing()", upd_dlg_block[:upd_dlg_block.index("launchInteractiveInstaller")])

        # 4. Single-instance IPC, CLI multi-file & Unicode, AUMID ordering, tab drag widget & detach.
        self.assertIn("initialPdfs", main_cpp)
        self.assertIn("tryForwardToExistingInstance(initialPdfs)", main_cpp)
        self.assertNotIn('scanPdf = QString::fromLocal8Bit(argv[++i]);', main_cpp)
        self.assertIn("recvBuf", mw_cpp)
        self.assertIn("tabDragWidget_", mw_h)
        self.assertIn("void onCloseTab(int index, bool recordClosed = true);", mw_h)
        self.assertIn("onCloseTab(index, false);", mw_cpp)

        # 5. Home favorite cache, async isEncrypted, invalidatePreview, embedded/read-only policy.
        self.assertIn("favoriteKeys_", home_h)
        self.assertIn("void invalidatePreview(const QString& path);", home_h)
        self.assertIn("readOnlyMode", home_cpp)
        self.assertIn("recentMenu_->menuAction()->setVisible(!embeddedMode_);", mw_cpp)
        self.assertIn("favMenu_->menuAction()->setVisible(!embeddedMode_);", mw_cpp)

        # 6. Worker pool / SceneService / searchThreadPool lifecycle.
        pool_idx = reader_cpp.index("QThreadPool& searchThreadPool()")
        self.assertIn("aboutToQuit", reader_cpp[pool_idx:pool_idx + 500])
        self.assertIn('!qEnvironmentVariableIsSet("LEAFLET_MUPDF_DIR")', raster_cpp)
        self.assertIn("readyReadStandardError", scene_cpp)
        self.assertIn("payloadLen > static_cast<quint64>(blob.size() - kLfswHeaderBytes)", scene_cpp)
        self.assertIn('QStringLiteral(".req")', scene_cpp[scene_cpp.index("void SceneService::cancelGeneration("):scene_cpp.index("void SceneService::cancelGeneration(") + 900])

    def test_share_action_in_file_menu_ribbon_and_windows_share(self):
        share_h = (ROOT / "native" / "qt_shell" / "src" / "windows_share.h").read_text(encoding="utf-8")
        share_cpp = (ROOT / "native" / "qt_shell" / "src" / "windows_share.cpp").read_text(encoding="utf-8")
        cmake = (ROOT / "native" / "qt_shell" / "CMakeLists.txt").read_text(encoding="utf-8")
        icons = (ROOT / "native" / "qt_shell" / "src" / "fluent_icons.cpp").read_text(encoding="utf-8")
        mw_h = (ROOT / "native" / "qt_shell" / "src" / "main_window.h").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")

        self.assertIn("showWindowsShareUiForFile(", share_h)
        self.assertIn("IDataTransferManagerInterop", share_cpp)
        self.assertIn("ShowShareUIForWindow", share_cpp)
        self.assertIn("SetStorageItemsReadOnly", share_cpp)
        self.assertIn("src/windows_share.cpp", cmake)
        self.assertIn("runtimeobject", cmake)
        self.assertIn('name == QLatin1String("share")', icons)

        self.assertIn("QAction* shareAct_ = nullptr;", mw_h)
        self.assertIn("void shareCurrentDocument();", mw_h)
        self.assertIn('addRibbonAction(QStringLiteral("share")', mw_cpp)
        self.assertIn("shareAct_);", mw_cpp)
        self.assertIn("fileMenu->addAction(shareAct_);", mw_cpp)
        self.assertIn("shareAct_,", mw_cpp[mw_cpp.index("void MainWindow::setReaderActionsForEditorMode"):mw_cpp.index("void MainWindow::syncToolbar")])
        sync_idx = mw_cpp.index("void MainWindow::syncToolbar()")
        sync_end = mw_cpp.find("\nvoid MainWindow::", sync_idx + 1)
        self.assertIn("shareAct_->setEnabled(", mw_cpp[sync_idx:sync_end if sync_end != -1 else sync_idx + 6000])
        sh_idx = mw_cpp.index("void MainWindow::shareCurrentDocument()")
        sh_block = mw_cpp[sh_idx:sh_idx + 1600]
        self.assertIn("hasUnsavedAnnotations()", sh_block)
        self.assertIn("showWindowsShareUiForFile(", sh_block)
        self.assertIn("setUrls(", sh_block)

    def test_menu_save_as_print_stepper_save_options_and_organizer_add(self):
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        reader_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        theme_cpp = (ROOT / "native" / "qt_shell" / "src" / "fluent_theme.cpp").read_text(encoding="utf-8")
        print_cpp = (ROOT / "native" / "qt_shell" / "src" / "print_dialog.cpp").read_text(encoding="utf-8")
        tools_h = (ROOT / "native" / "qt_shell" / "src" / "pdf_tools_dialogs.h").read_text(encoding="utf-8")
        org_h = (ROOT / "native" / "qt_shell" / "src" / "page_organizer_dialog.h").read_text(encoding="utf-8")
        ops_cpp = (ROOT / "native" / "qt_shell" / "src" / "editor_worker" / "editor_pdf_ops.cpp").read_text(encoding="utf-8")

        # 1. Compact Recent Files & Favorites submenus
        rec_idx = mw_cpp.index("void MainWindow::rebuildRecentMenu()")
        rec_block = mw_cpp[rec_idx:mw_cpp.index("void MainWindow::rebuildFavMenu()")]
        self.assertIn("kMaxRecentMenuItems = 10", rec_block)
        self.assertIn("setMaximumWidth(360)", rec_block)
        self.assertIn("elidedText(", rec_block)
        self.assertIn("홈에서 모두 보기 (%1)...", rec_block)
        fav_idx = mw_cpp.index("void MainWindow::rebuildFavMenu()")
        fav_block = mw_cpp[fav_idx:fav_idx + 1500]
        self.assertIn("setMaximumWidth(360)", fav_block)
        self.assertIn("elidedText(", fav_block)

        # 2. Save As enabled for unmodified PDFs & HWP/HWPX; duplicate sidecar & Export to PDF removed
        mw_h = (ROOT / "native" / "qt_shell" / "src" / "main_window.h").read_text(encoding="utf-8")
        dlg_cpp = (ROOT / "native" / "qt_shell" / "src" / "app_dialogs.cpp").read_text(encoding="utf-8")
        sync_idx = mw_cpp.index("void MainWindow::syncToolbar()")
        sync_end = mw_cpp.find("\nvoid MainWindow::", sync_idx + 1)
        sync_block = mw_cpp[sync_idx:sync_end if sync_end != -1 else sync_idx + 6000]
        self.assertIn("annotSaveAsAct_->setEnabled(hasDoc && tab)", sync_block)
        save_as_act_block = mw_cpp[mw_cpp.index("annotSaveAsAct_ = new QAction"):mw_cpp.index("annotSaveAsAct_ = new QAction") + 400]
        self.assertIn("Qt::CTRL | Qt::SHIFT | Qt::Key_S", save_as_act_block)
        self.assertIn("exportHancomPdf()", save_as_act_block)
        self.assertNotIn("annotSidecarAct_", mw_cpp)
        self.assertNotIn("annotSidecarAct_", mw_h)
        self.assertNotIn("exportPdfAct_", mw_cpp)
        self.assertNotIn("exportPdfAct_", mw_h)
        self.assertIn("sidecarCheck", dlg_cpp)
        save_as_idx = reader_cpp.index("bool ReaderTab::saveReaderAnnotationsAs()")
        save_as_block = reader_cpp[save_as_idx:save_as_idx + 2800]
        self.assertIn("displayPath_", save_as_block)
        self.assertIn("renderPdfPath_", save_as_block)
        self.assertIn("src.close();", save_as_block)

        # 3. Save Options embedded in Windows native Save As dialog (removed from standalone menus)
        ed_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")
        win_save_h = (ROOT / "native" / "qt_shell" / "src" / "windows_save_dialog.h").read_text(encoding="utf-8")
        win_save_cpp = (ROOT / "native" / "qt_shell" / "src" / "windows_save_dialog.cpp").read_text(encoding="utf-8")
        self.assertNotIn("saveOptionsAct_", mw_cpp)
        self.assertNotIn("saveOptionsAct_", mw_h)
        self.assertNotIn("saveOptionsAct", ed_cpp)
        self.assertNotIn("savePdfAAct_", mw_cpp)
        self.assertNotIn("savePdfAAct_", mw_h)
        self.assertNotIn("savePdfAAct", ed_cpp)
        self.assertNotIn("cropDialogAct", ed_cpp)
        self.assertNotIn("replaceListAct", ed_cpp)
        self.assertNotIn("addTextAtDialogAct", ed_cpp)
        self.assertNotIn("saveAsBtn", org_h)
        self.assertIn("inPlaceFileSave ? trKo(\"저장 (적용)\") : trKo(\"적용\")", org_h)
        self.assertIn("IFileSaveDialog", win_save_cpp)
        self.assertIn("IFileDialogCustomize", win_save_cpp)
        self.assertIn("AddPushButton", win_save_cpp)
        self.assertIn("IFileDialogControlEvents", win_save_cpp)
        self.assertIn("OnButtonClicked", win_save_cpp)
        self.assertIn("SetControlLabel", win_save_cpp)
        self.assertIn("dpiRowWidget", win_save_cpp)
        self.assertIn("FramelessWindowHint", win_save_cpp)
        self.assertIn("WindowDeactivate", win_save_cpp)
        self.assertIn("EnumChildWindows", win_save_cpp)
        self.assertIn("QButtonGroup", win_save_cpp)
        self.assertIn("lastFlyoutCloseTick_", win_save_cpp)
        self.assertIn('"72 DPI"', win_save_cpp)
        self.assertIn("checkedDpi >= 0", win_save_cpp)
        self.assertIn('"72 DPI"', tools_h)
        self.assertIn("원본 해상도", tools_h)
        self.assertIn("showWindowsSavePdfDialog(", win_save_h)
        self.assertIn("showWindowsSavePdfDialog(", reader_cpp)
        self.assertIn("showWindowsSavePdfDialog(", ed_cpp)

        # 3b. Editor reloadPreservingView and inline text commit never jump to top of same page
        rpv_idx = ed_cpp.index("bool reloadPreservingView(")
        rpv_block = ed_cpp[rpv_idx:rpv_idx + 900]
        self.assertIn("clampedTarget != clampedSaved", rpv_block)
        cit_idx = ed_cpp.index("void commitInlineTextSession()")
        cit_block = ed_cpp[cit_idx:cit_idx + 2400]
        self.assertIn("applySingleOp(op, -1);", cit_block)
        self.assertNotIn("applySingleOp(op, page);", cit_block)

        # 4. Print Settings Fluent - [ value ] + steppers & disabled input theme
        self.assertIn("QComboBox:disabled", theme_cpp)
        self.assertIn('QWidget[stepperBox="true"] QToolButton', theme_cpp)
        self.assertIn("QAbstractSpinBox::NoButtons", print_cpp)
        self.assertIn('fluentIcon(QStringLiteral("minus"', print_cpp)
        self.assertIn('fluentIcon(QStringLiteral("plus"', print_cpp)
        self.assertIn("makeStepper(fromSpin,", print_cpp)
        self.assertIn("makeStepper(toSpin,", print_cpp)
        self.assertIn("makeStepper(copiesSpin,", print_cpp)

        # 5. Save Options indented dpiRowWidget toggled together with rasterCheck
        self.assertIn("dpiRowWidget->setEnabled(false);", tools_h)
        self.assertIn("QObject::connect(rasterCheck, &QCheckBox::toggled, dpiRowWidget, &QWidget::setEnabled);", tools_h)
        self.assertIn("setContentsMargins(24, 0, 0, 0)", tools_h)

        # 6. Page Organizer + menu & image/PDF drag-drop
        self.assertIn("isOrganizerImageFile", org_h)
        self.assertIn("extractInsertablePaths", org_h)
        self.assertIn("addPageBtn->setPopupMode(QToolButton::InstantPopup);", org_h)
        self.assertIn("파일에서 추가 (PDF / 이미지)...", org_h)
        self.assertIn("빈 페이지 추가", org_h)
        self.assertIn("images_to_pdf", org_h)
        self.assertIn('"webp"', ops_cpp)
        self.assertIn('"gif"', ops_cpp)

    def test_editor_worker_rasterize_dpi_and_organizer_image_insert(self):
        editor_exe = ROOT / "native" / "bin" / "qt_shell" / "leaflet-editor.exe"
        if not editor_exe.is_file():
            self.skipTest("leaflet-editor.exe is not built")

        def run_worker(payload: dict) -> dict:
            proc = subprocess.run(
                [str(editor_exe)],
                input=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
                capture_output=True,
                timeout=30,
            )
            data = json.loads(proc.stdout.decode("utf-8")) if proc.stdout else {}
            self.assertEqual(proc.returncode, 0, f"{data}\n{proc.stderr.decode('utf-8', 'replace')}")
            self.assertNotIn("error", data, data)
            return data

        # A. Verify rasterize_dpi scales output image pixel dimensions (300 DPI == 2x of 150 DPI)
        src_one = self.root / "dpi_src.pdf"
        with pymupdf.open() as d:
            p = d.new_page(width=288, height=288)  # 4 x 4 inches
            p.insert_text((36, 72), "DPI Check")
            d.save(str(src_one))

        out_72 = self.root / "dpi_72.pdf"
        out_150 = self.root / "dpi_150.pdf"
        out_300 = self.root / "dpi_300.pdf"
        out_orig_vec = self.root / "dpi_orig_vec.pdf"
        run_worker({"source": str(src_one), "output": str(out_72), "operations": [], "rasterize_dpi": 72})
        run_worker({"source": str(src_one), "output": str(out_150), "operations": [], "rasterize_dpi": 150})
        run_worker({"source": str(src_one), "output": str(out_300), "operations": [], "rasterize_dpi": 300})
        run_worker({"source": str(src_one), "output": str(out_orig_vec), "operations": [], "rasterize_dpi": 0})

        with pymupdf.open(str(out_72)) as d72, pymupdf.open(str(out_150)) as d150, pymupdf.open(str(out_300)) as d300, pymupdf.open(str(out_orig_vec)) as dov:
            w72, h72 = d72[0].get_images(full=True)[0][2:4]
            w150, h150 = d150[0].get_images(full=True)[0][2:4]
            w300, h300 = d300[0].get_images(full=True)[0][2:4]
            wov, hov = dov[0].get_images(full=True)[0][2:4]
            self.assertAlmostEqual(w72, 288, delta=4)
            self.assertAlmostEqual(h72, 288, delta=4)
            self.assertAlmostEqual(w150, 600, delta=4)
            self.assertAlmostEqual(h150, 600, delta=4)
            self.assertAlmostEqual(w300, 1200, delta=4)
            self.assertAlmostEqual(h300, 1200, delta=4)
            # Vector-only page falls back to 300 DPI for Original (0)
            self.assertAlmostEqual(wov, 1200, delta=4)
            self.assertAlmostEqual(hov, 1200, delta=4)

        # A2. Verify Original (0) preserves native DPI of an image-backed PDF (480x360 px on 240x180 pt = 144 DPI)
        pix_nat = pymupdf.Pixmap(pymupdf.csRGB, (0, 0, 480, 360), False)
        pix_nat.set_rect(pix_nat.irect, (20, 140, 200))
        nat_png = self.root / "nat_144.png"
        pix_nat.save(str(nat_png))
        src_img = self.root / "nat_img.pdf"
        with pymupdf.open() as di:
            pi = di.new_page(width=240, height=180)
            pi.insert_image(pi.rect, filename=str(nat_png))
            di.save(str(src_img))
        out_orig_img = self.root / "dpi_orig_img.pdf"
        run_worker({"source": str(src_img), "output": str(out_orig_img), "operations": [], "rasterize_dpi": 0})
        with pymupdf.open(str(out_orig_img)) as doi:
            wi, hi = doi[0].get_images(full=True)[0][2:4]
            self.assertAlmostEqual(wi, 480, delta=4)
            self.assertAlmostEqual(hi, 360, delta=4)

        # A3. Verify pdf_to_images accepts 72 and 0 (Original)
        img_out_dir = self.root / "p2i_out"
        res72 = run_worker({"tool": "pdf_to_images", "source": str(src_img), "output_dir": str(img_out_dir), "format": "png", "dpi": 72})
        p72 = pymupdf.Pixmap(res72["files"][0])
        self.assertAlmostEqual(p72.width, 240, delta=4)
        self.assertAlmostEqual(p72.height, 180, delta=4)
        res0 = run_worker({"tool": "pdf_to_images", "source": str(src_img), "output_dir": str(self.root / "p2i_orig"), "format": "png", "dpi": 0})
        p0 = pymupdf.Pixmap(res0["files"][0])
        self.assertAlmostEqual(p0.width, 480, delta=4)
        self.assertAlmostEqual(p0.height, 360, delta=4)

        # B. Verify images_to_pdf + insert_pdf inserts a PNG image page cleanly (1 -> 2 pages)
        pix = pymupdf.Pixmap(pymupdf.csRGB, (0, 0, 120, 90), False)
        pix.set_rect(pix.irect, (40, 120, 220))
        img_path = self.root / "sample_add.png"
        pix.save(str(img_path))

        img_pdf = self.root / "img_converted.pdf"
        res_img = run_worker({"tool": "images_to_pdf", "files": [str(img_path)], "output": str(img_pdf)})
        self.assertEqual(res_img["pages"], 1)

        merged_pdf = self.root / "merged_with_img.pdf"
        res_ins = run_worker({
            "source": str(src_one),
            "output": str(merged_pdf),
            "operations": [{"action": "insert_pdf", "at": 1, "file": str(img_pdf)}],
        })
        self.assertEqual(res_ins["pages"], 2)
        with pymupdf.open(str(merged_pdf)) as dm:
            self.assertEqual(len(dm), 2)
            self.assertTrue(dm[1].get_images(full=True))

    def test_no_duplicate_menu_actions_across_reader_and_editor(self):
        import re
        from collections import defaultdict

        def extract_balanced_connect_bodies(src: str) -> dict[str, list[str]]:
            handlers: dict[str, list[str]] = defaultdict(list)
            pat = re.compile(r"(?:QObject::)?connect\(\s*(\w+)\s*,\s*&QAction::triggered\s*,")
            for m in pat.finditer(src):
                var = m.group(1)
                start = m.start()
                paren = 0
                i = src.find("(", start)
                if i < 0:
                    continue
                while i < len(src):
                    ch = src[i]
                    if ch == "(":
                        paren += 1
                    elif ch == ")":
                        paren -= 1
                        if paren == 0:
                            break
                    i += 1
                call = src[m.end():i]
                brace = call.find("{")
                if brace >= 0:
                    body = call[brace:]
                else:
                    body = call
                norm = re.sub(r"\s+", " ", body).strip()
                if norm:
                    handlers[var].append(norm)
            return handlers

        # 1. Reader menu bar (MainWindow::buildMenus)
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        bm_start = mw_cpp.index("void MainWindow::buildMenus()")
        bm_end = mw_cpp.index("void MainWindow::rebuildRecentMenu()", bm_start)
        bm_src = mw_cpp[bm_start:bm_end]

        ba_start = mw_cpp.index("void MainWindow::setupUi()")
        ba_end = bm_start
        reader_handlers = extract_balanced_connect_bodies(mw_cpp[ba_start:ba_end] + "\n" + bm_src)

        reader_adds: dict[str, list[str]] = defaultdict(list)
        for m in re.finditer(r"(\w*Menu_?)->addAction\(\s*(\w+Act_)\s*\)\s*;", bm_src):
            menu_var, act_var = m.group(1), m.group(2)
            reader_adds[act_var].append(menu_var)
        reader_dup_ptrs = {k: v for k, v in reader_adds.items() if len(v) > 1}
        self.assertEqual(reader_dup_ptrs, {}, f"Reader QActions added to multiple menus: {reader_dup_ptrs}")

        # Check distinct Reader menu actions do not share the exact same triggered handler body.
        reader_allowlist = {"sidebarSearchAct_"}  # part of View -> Sidebar radio group; Search lives in Edit
        reader_by_body: dict[str, list[str]] = defaultdict(list)
        for act_var in reader_adds:
            if act_var in reader_allowlist:
                continue
            for body in reader_handlers.get(act_var, []):
                reader_by_body[body].append(act_var)
        reader_dup_handlers = {b: vs for b, vs in reader_by_body.items() if len(set(vs)) > 1}
        self.assertEqual(reader_dup_handlers, {}, f"Reader menu actions share identical handlers: {reader_dup_handlers}")

        # 2. Editor menu bar (NativePdfEditor)
        ed_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")
        ed_mb_start = ed_cpp.index("// 4. Fluent MenuBar")
        ed_mb_end = ed_cpp.index("// 5. Fluent CommandBar", ed_mb_start)
        ed_mb_src = ed_cpp[ed_mb_start:ed_mb_end]
        ed_handlers = extract_balanced_connect_bodies(ed_cpp)

        ed_adds: dict[str, list[str]] = defaultdict(list)
        for m in re.finditer(r"(fileMenu|editMenu|toolsMenu|viewMenu)->addAction\(\s*(\w+)\s*\)\s*;", ed_mb_src):
            menu_var, act_var = m.group(1), m.group(2)
            ed_adds[act_var].append(menu_var)
        ed_dup_ptrs = {k: v for k, v in ed_adds.items() if len(v) > 1}
        self.assertEqual(ed_dup_ptrs, {}, f"Editor QActions added to multiple menus: {ed_dup_ptrs}")

        ed_by_body: dict[str, list[str]] = defaultdict(list)
        for act_var in ed_adds:
            for body in ed_handlers.get(act_var, []):
                ed_by_body[body].append(act_var)
        ed_dup_handlers = {b: vs for b, vs in ed_by_body.items() if len(set(vs)) > 1}
        self.assertEqual(ed_dup_handlers, {}, f"Editor menu actions share identical handlers: {ed_dup_handlers}")

    def test_p2_wave1_ui_details_help_prefs_chrome_tabs_home_locale(self):
        dlg_cpp = (ROOT / "native" / "qt_shell" / "src" / "app_dialogs.cpp").read_text(encoding="utf-8")
        chrome_cpp = (ROOT / "native" / "qt_shell" / "src" / "window_chrome.cpp").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        home_h = (ROOT / "native" / "qt_shell" / "src" / "home_page.h").read_text(encoding="utf-8")
        home_cpp = (ROOT / "native" / "qt_shell" / "src" / "home_page.cpp").read_text(encoding="utf-8")
        i18n_h = (ROOT / "native" / "qt_shell" / "src" / "i18n.h").read_text(encoding="utf-8")
        settings_cpp = (ROOT / "native" / "qt_shell" / "src" / "settings_store.cpp").read_text(encoding="utf-8")

        # 1. Help dialog double-percent fix.
        help_idx = dlg_cpp.index("void MainWindow::showHelpDialog()")
        help_block = dlg_cpp[help_idx:help_idx + 5000]
        self.assertNotIn("1%%", help_block)
        self.assertNotIn("100%%", help_block)
        self.assertNotIn("3200%%", help_block)

        # 2. Preferences reset covers sidecarCheck and 1024 MB disk cache default.
        pref_idx = dlg_cpp.index("auto* resetBtn = new QPushButton")
        pref_block = dlg_cpp[pref_idx:pref_idx + 700]
        self.assertIn("sidecarCheck->setChecked(false);", pref_block)
        self.assertIn("diskCacheCombo->findData(1024)", pref_block)

        # 3. Restore caption button transparent geometry & reduced top resize handle height.
        rest_idx = chrome_cpp.index("case Kind::Restore:")
        rest_block = chrome_cpp[rest_idx:rest_idx + 450]
        self.assertNotIn("fillRect", rest_block)
        rh_idx = chrome_cpp.index("void WindowChrome::syncResizeHandles()")
        rh_block = chrome_cpp[rh_idx:rh_idx + 900]
        self.assertIn("constexpr int topEdge = 2;", rh_block)

        # 4. Case-insensitive duplicate tab check on Windows.
        od_idx = mw_cpp.index("bool MainWindow::openDocument(")
        od_block = mw_cpp[od_idx:od_idx + 900]
        self.assertIn("Qt::CaseInsensitive", od_block)
        self.assertIn("normDocPath", od_block)

        # 5. Home dark-mode star contrast & missing-file prompt on context menu Open.
        self.assertIn("favStarDark_", home_cpp)
        self.assertIn("outlineStarDark_", home_cpp)
        self.assertIn("void requestOpenPath(const QString& path);", home_h)
        ctx_idx = home_cpp.index("if (chosen == openAct)")
        self.assertIn("requestOpenPath(path);", home_cpp[ctx_idx:ctx_idx + 120])

        # 6. Locale normalization handles underscores (e.g. en_US, ko_KR).
        self.assertIn("replace(QLatin1Char('_'), QLatin1Char('-'))", i18n_h)
        self.assertIn("normalizeUiLangToken", settings_cpp)
        self.assertIn("replace(QLatin1Char('_'), QLatin1Char('-'))", settings_cpp)

    def test_p2_wave2_reader_parity_features(self):
        canvas_h = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.h").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        rt_h = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.h").read_text(encoding="utf-8")
        rt_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        ad_h = (ROOT / "native" / "qt_shell" / "src" / "annotation_dialog.h").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")

        # 1. Physical DPI 100% actualSize() (via inspectScreenDisplay + computeEffectivePhysicalDpi).
        act_idx = canvas_cpp.index("Dx12Canvas::inspectScreenDisplay")
        act_block = canvas_cpp[act_idx:canvas_cpp.index("void Dx12Canvas::goToPage")]
        self.assertIn("physicalDotsPerInchX", act_block)
        self.assertIn("physicalDotsPerInchY", act_block)
        self.assertIn("computeEffectivePhysicalDpi", act_block)
        self.assertIn("72.0", act_block)

        # 2. Async canvas annotation cache, hover tooltip, click open, right-click menu.
        self.assertIn("pageAnnotsCache_", canvas_h)
        self.assertIn("void noteAnnotClicked(const PdfAnnot& annot);", canvas_h)
        self.assertIn("void annotEditRequested(const PdfAnnot& annot);", canvas_h)
        self.assertIn("void annotDeleteRequested(const PdfAnnot& annot);", canvas_h)
        self.assertIn("QToolTip::showText", canvas_cpp)
        self.assertIn("annotAtViewportPos(event->pos(), ap, annot, true)", canvas_cpp)
        self.assertIn("void ReaderTab::editCanvasAnnotation", rt_cpp)
        self.assertIn("void ReaderTab::deleteCanvasAnnotation", rt_cpp)

        # 3. Two-page secondary thumbnail highlight, rotated thumbnails, scrollbar search ticks.
        self.assertIn("class SearchTickScrollBar", rt_cpp)
        self.assertIn("setSecondaryHighlightPage", rt_cpp)
        self.assertIn("void ReaderTab::syncThumbnailHighlight()", rt_cpp)
        self.assertIn("rotateNormRect", rt_cpp)
        self.assertIn("unrotateNormPoint", rt_cpp)
        self.assertIn("painter->rotate(rot);", rt_cpp)

        # 4. Bookmark drag reorder, inline F2 rename, and current-section sync.
        self.assertIn("class OutlineTreeWidget", rt_cpp)
        self.assertIn("QAbstractItemView::EditKeyPressed", rt_cpp)
        self.assertIn("QAbstractItemView::InternalMove", rt_cpp)
        self.assertIn("void ReaderTab::syncOutlineToPage(int page)", rt_cpp)
        self.assertIn("void ReaderTab::commitOutlineDragOrder()", rt_cpp)
        self.assertIn("populatingOutline_", rt_h)

        # 5. Non-destructive in-memory search OCR.
        self.assertIn("inMemoryOcrByPage_", rt_h)
        self.assertIn("searchTempOcrBtn_", rt_h)
        self.assertIn("void ReaderTab::startInMemorySearchOcr()", rt_cpp)
        self.assertIn("void ReaderTab::cancelInMemorySearchOcr()", rt_cpp)
        self.assertIn("const bool canTempOcr = likelyScanned && !isHwpx_", rt_cpp)

        # 6. HWPX memo support in Annotation Manager.
        self.assertIn("loadHwpxMemos", ad_h)
        self.assertIn("onEditHwpxMemo", ad_h)
        self.assertIn("onDeleteHwpxMemo", ad_h)
        self.assertIn("cb.loadHwpxMemos =", rt_cpp)
        self.assertIn("cb.onEditHwpxMemo =", rt_cpp)
        self.assertIn("cb.onDeleteHwpxMemo =", rt_cpp)
        self.assertIn('endsWith(QStringLiteral(".hwpx"), Qt::CaseInsensitive)', mw_cpp[mw_cpp.index("if (annotManagerAct_)"):mw_cpp.index("if (annotManagerAct_)") + 260])

    def test_editor_worker_hwpx_memo_roundtrip_for_annotation_manager(self):
        import json, shutil, subprocess, tempfile, zipfile

        editor_exe = ROOT / "native" / "bin" / "qt_shell" / "leaflet-editor.exe"
        sample_hwpx = next((ROOT / "editor example").glob("*.hwpx"), None)
        if not editor_exe.exists() or sample_hwpx is None:
            self.skipTest("leaflet-editor.exe or sample HWPX not available")

        def call_worker(payload: dict) -> dict:
            r = subprocess.run(
                [str(editor_exe)],
                input=json.dumps(payload).encode("utf-8"),
                capture_output=True,
                timeout=30,
            )
            self.assertEqual(r.returncode, 0, r.stderr.decode("utf-8", errors="replace"))
            data = json.loads(r.stdout.decode("utf-8"))
            self.assertTrue(data.get("ok", True), data)
            return data

        with tempfile.TemporaryDirectory() as td:
            dst = Path(td) / "memo_test.hwpx"
            shutil.copy2(sample_hwpx, dst)
            info = call_worker({"tool": "hwpx_inspect", "source": str(dst)})
            runs = info.get("runs", [])
            if not runs:
                self.skipTest("Sample HWPX has no text runs")
            call_worker({
                "tool": "hwpx_save",
                "source": str(dst),
                "text_edits": [],
                "memo_edits": [],
                "memo_deletes": [],
                "memo_adds": [{"run_index": runs[0]["index"], "author": "Tester", "text": "Initial memo"}],
            })
            inspected = call_worker({"tool": "hwpx_inspect", "source": str(dst)})
            memos = inspected.get("memos", [])
            self.assertGreaterEqual(len(memos), 1)
            target_idx = memos[-1]["index"]
            call_worker({
                "tool": "hwpx_save",
                "source": str(dst),
                "text_edits": [],
                "memo_edits": [{"index": target_idx, "text": "Edited memo"}],
                "memo_deletes": [],
                "memo_adds": [],
            })
            inspected2 = call_worker({"tool": "hwpx_inspect", "source": str(dst)})
            self.assertTrue(any(m.get("text") == "Edited memo" for m in inspected2.get("memos", [])))
            call_worker({
                "tool": "hwpx_save",
                "source": str(dst),
                "text_edits": [],
                "memo_edits": [],
                "memo_deletes": [target_idx],
                "memo_adds": [],
            })
            inspected3 = call_worker({"tool": "hwpx_inspect", "source": str(dst)})
            self.assertFalse(any(m.get("text") == "Edited memo" for m in inspected3.get("memos", [])))
            self.assertTrue(zipfile.is_zipfile(dst))

    def test_preferences_clear_cache_wiring(self):
        dlg_cpp = (ROOT / "native" / "qt_shell" / "src" / "app_dialogs.cpp").read_text(encoding="utf-8")
        mw_h = (ROOT / "native" / "qt_shell" / "src" / "main_window.h").read_text(encoding="utf-8")
        ss_h = (ROOT / "native" / "qt_shell" / "src" / "scene_service.h").read_text(encoding="utf-8")
        ss_cpp = (ROOT / "native" / "qt_shell" / "src" / "scene_service.cpp").read_text(encoding="utf-8")
        canvas_h = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.h").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        home_h = (ROOT / "native" / "qt_shell" / "src" / "home_page.h").read_text(encoding="utf-8")
        home_cpp = (ROOT / "native" / "qt_shell" / "src" / "home_page.cpp").read_text(encoding="utf-8")

        self.assertIn("void stopWorkers();", ss_h)
        self.assertIn("void SceneService::stopWorkers()", ss_cpp)
        self.assertIn("inkService_->stopWorkers();", ss_cpp)
        self.assertIn("void clearRenderCache();", canvas_h)
        self.assertIn("void Dx12Canvas::clearRenderCache()", canvas_cpp)
        self.assertIn("void clearPreviewCache();", home_h)
        self.assertIn("void HomePage::clearPreviewCache()", home_cpp)
        self.assertIn("qint64 computeDiskCacheBytes() const;", mw_h)
        self.assertIn("qint64 clearAllCaches();", mw_h)
        self.assertIn('setObjectName(QStringLiteral("clearCacheButton"))', dlg_cpp)
        self.assertIn("sceneService_->stopWorkers();", dlg_cpp)
        self.assertIn('QStringLiteral("-wal")', dlg_cpp)
        self.assertIn('QStringLiteral("-shm")', dlg_cpp)
        self.assertIn('QStringLiteral("-journal")', dlg_cpp)
        self.assertIn("homePage_->clearPreviewCache();", dlg_cpp)
        self.assertIn("tab->canvas()->clearRenderCache();", dlg_cpp)

    def test_export_dialog_and_worker_tools(self):
        import json, subprocess, tempfile
        import pymupdf as fitz

        mw_h = (ROOT / "native" / "qt_shell" / "src" / "main_window.h").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        exp_h = (ROOT / "native" / "qt_shell" / "src" / "export_dialog.h").read_text(encoding="utf-8")

        # File -> Export replaces Tools -> PDF -> Images and reuses Page Organizer grid.
        self.assertIn("exportAct_", mw_h)
        self.assertNotIn("pdfToImagesAct_", mw_h)
        self.assertIn("fileMenu->addAction(exportAct_);", mw_cpp)
        self.assertIn("OrganizerGridList", exp_h)
        self.assertIn("OrganizerCardDelegate", exp_h)
        self.assertIn('QAbstractItemView::NoDragDrop', exp_h)
        self.assertIn('parseSimplePageSelection', exp_h)
        for tool in ("pdf_to_images", "export_text", "extract_images"):
            self.assertIn(f'"{tool}"', exp_h)

        # Ensure dialog stylesheets use contiguous %1..%N placeholders (no QString::arg shift).
        import re
        for hdr_name in ("export_dialog.h", "page_organizer_dialog.h"):
            hdr_src = (ROOT / "native" / "qt_shell" / "src" / hdr_name).read_text(encoding="utf-8")
            ss_match = re.search(r'dialog\.setStyleSheet\(QStringLiteral\(R"\((.*?)\)"\)\.arg\((.*?)\)\);', hdr_src, re.S)
            self.assertIsNotNone(ss_match, f"Stylesheet block not found in {hdr_name}")
            nums = sorted({int(n) for n in re.findall(r"%(\d+)", ss_match.group(1))})
            self.assertEqual(nums, list(range(1, len(nums) + 1)), f"Non-contiguous %N in {hdr_name}: {nums}")
            args_count = len([a.strip() for a in ss_match.group(2).split(",") if a.strip()])
            self.assertEqual(args_count, len(nums), f"Arg count mismatch in {hdr_name}: {args_count} vs {nums}")

        # Ensure accent buttons have disabled styling in both light and dark themes,
        # mode chips keep fixed font weight & measured minimum width, and initial selection uses selectAll().
        theme_cpp = (ROOT / "native" / "qt_shell" / "src" / "fluent_theme.cpp").read_text(encoding="utf-8")
        self.assertEqual(theme_cpp.count('QPushButton[accent="true"]:disabled'), 2)
        self.assertIn("QFontMetrics", exp_h)
        self.assertIn("setMinimumWidth", exp_h)
        self.assertIn("list->selectAll();", exp_h)
        checked_block = exp_h[exp_h.index('exportModeChip="true"]:checked'):exp_h.index('exportModeChip="true"]:checked') + 200]
        self.assertNotIn("font-weight:", checked_block)
        self.assertIn("QButtonGroup::idToggled", exp_h)

    def test_p2_wave3a_editor_objects_and_layout_previews(self):
        import json, subprocess, tempfile
        import pymupdf as fitz

        canvas_h = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.h").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        ed_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")

        # 8-handle resize, aspect lock, hover highlight, Shift+Arrow 10mm nudge.
        self.assertIn("setObjectAspectLocked", canvas_h)
        self.assertIn("hitTestObjectHandle", canvas_cpp)
        self.assertIn("hoveredObjectId_", canvas_h)
        self.assertIn("10.0 * kNudgePt", canvas_cpp)
        self.assertIn("objectAspectLocked_", canvas_cpp)

        # Object style/aspect controls & layout dialog previews.
        self.assertIn("objAspectCheck", ed_cpp)
        self.assertIn("objStyleBox", ed_cpp)
        self.assertIn("commitObjectStyle", ed_cpp)
        self.assertIn("BindingGuidePreviewWidget", ed_cpp)
        self.assertIn("CropPreviewWidget", ed_cpp)
        self.assertIn("buildPageScopeControls", ed_cpp)
        self.assertIn("uniformBleed", ed_cpp)
        self.assertIn("현재 페이지 크기", ed_cpp)

        # Runtime worker test: rectangle style update + inspect_objects roundtrip + individual bleed.
        editor_exe = ROOT / "native" / "bin" / "qt_shell" / "leaflet-editor.exe"
        if not editor_exe.exists():
            self.skipTest("leaflet-editor.exe not built")

        def run_worker(payload: dict) -> dict:
            r = subprocess.run(
                [str(editor_exe)],
                input=json.dumps(payload).encode("utf-8"),
                capture_output=True,
                timeout=30,
            )
            self.assertEqual(r.returncode, 0, r.stderr.decode("utf-8", errors="replace"))
            data = json.loads(r.stdout.decode("utf-8"))
            self.assertTrue(data.get("ok", True), data)
            return data

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            src = td_path / "obj.pdf"
            out1 = td_path / "obj1.pdf"
            out2 = td_path / "obj2.pdf"
            doc = fitz.open()
            doc.new_page(width=400, height=400)
            doc.save(src)
            doc.close()

            run_worker({
                "source": str(src),
                "output": str(out1),
                "operations": [
                    {
                        "action": "add_rect",
                        "page": 0,
                        "id": "rect-style-test",
                        "rect": [40, 40, 140, 100],
                        "stroke": [0.1, 0.2, 0.8],
                        "line_width": 1.5,
                    },
                    {
                        "action": "move_object",
                        "page": 0,
                        "id": "rect-style-test",
                        "rect": [50, 60, 170, 130],
                        "stroke": [0.9, 0.1, 0.1],
                        "fill": [0.2, 0.8, 0.3],
                        "line_width": 3.5,
                    },
                ],
            })
            insp = run_worker({"tool": "inspect_objects", "source": str(out1), "page": 0})
            objs = [o for o in insp.get("objects", []) if o.get("id") == "rect-style-test"]
            self.assertEqual(len(objs), 1)
            self.assertAlmostEqual(objs[0]["line_width"], 3.5, places=2)
            self.assertAlmostEqual(objs[0]["stroke"][0], 0.9, places=2)
            self.assertAlmostEqual(objs[0]["fill"][1], 0.8, places=2)

            # Clear fill and apply individual 4-side bleed.
            run_worker({
                "source": str(out1),
                "output": str(out2),
                "operations": [
                    {
                        "action": "move_object",
                        "page": 0,
                        "id": "rect-style-test",
                        "rect": [50, 60, 170, 130],
                        "fill": None,
                    },
                    {
                        "action": "bleed",
                        "pages": [0],
                        "left": 10.0,
                        "top": 20.0,
                        "right": 30.0,
                        "bottom": 40.0,
                    },
                ],
            })
            insp2 = run_worker({"tool": "inspect_objects", "source": str(out2), "page": 0})
            objs2 = [o for o in insp2.get("objects", []) if o.get("id") == "rect-style-test"]
            self.assertNotIn("fill", objs2[0])
            with fitz.open(out2) as d2:
                mb = d2[0].mediabox
                bb = d2[0].bleedbox
                self.assertAlmostEqual(mb.width, 440.0, delta=0.5)
                self.assertAlmostEqual(mb.height, 460.0, delta=0.5)
                self.assertAlmostEqual(bb.width, 440.0, delta=0.5)
                self.assertAlmostEqual(bb.height, 460.0, delta=0.5)
                self.assertAlmostEqual(d2[0].trimbox.width, 400.0, delta=0.5)
                self.assertAlmostEqual(d2[0].trimbox.height, 400.0, delta=0.5)


        # Runtime worker test against leaflet-editor.exe
        editor_exe = ROOT / "native" / "bin" / "qt_shell" / "leaflet-editor.exe"
        if not editor_exe.exists():
            self.skipTest("leaflet-editor.exe not built")

        def run_worker(payload: dict) -> dict:
            r = subprocess.run(
                [str(editor_exe)],
                input=json.dumps(payload).encode("utf-8"),
                capture_output=True,
                timeout=30,
            )
            self.assertEqual(r.returncode, 0, r.stderr.decode("utf-8", errors="replace"))
            data = json.loads(r.stdout.decode("utf-8"))
            self.assertTrue(data.get("ok", True), data)
            return data

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            pdf = td_path / "sample.pdf"
            doc = fitz.open()
            p1 = doc.new_page(width=400, height=400)
            p1.insert_text((40, 80), "Hello Export Page One", fontsize=14)
            pix = fitz.Pixmap(fitz.csRGB, fitz.IRect(0, 0, 64, 48), False)
            pix.clear_with(128)
            img_bytes = pix.tobytes("png")
            xref = p1.insert_image(fitz.Rect(40, 120, 200, 240), stream=img_bytes)
            p2 = doc.new_page(width=400, height=400)
            p2.insert_text((40, 80), "Second Page Text", fontsize=14)
            # Re-use same image xref on page 2 to verify deduplication.
            p2.insert_image(fitz.Rect(40, 120, 200, 240), xref=xref)
            doc.save(pdf)
            doc.close()

            # export_text (txt)
            txt_out = td_path / "out.txt"
            res_txt = run_worker({
                "tool": "export_text",
                "source": str(pdf),
                "output": str(txt_out),
                "format": "txt",
                "page_headers": True,
                "pages": [0, 1],
            })
            self.assertEqual(res_txt["pages"], 2)
            txt_body = txt_out.read_text(encoding="utf-8")
            self.assertIn("Hello Export Page One", txt_body)
            self.assertIn("Second Page Text", txt_body)

            # export_text (md)
            md_out = td_path / "out.md"
            run_worker({
                "tool": "export_text",
                "source": str(pdf),
                "output": str(md_out),
                "format": "md",
                "page_headers": True,
                "pages": [1],
            })
            md_body = md_out.read_text(encoding="utf-8")
            self.assertIn("## ", md_body)
            self.assertIn("Second Page Text", md_body)
            self.assertNotIn("Hello Export Page One", md_body)

            # extract_images (deduplicated across pages 1 & 2)
            ext_dir = td_path / "orig_imgs"
            res_ext = run_worker({
                "tool": "extract_images",
                "source": str(pdf),
                "output_dir": str(ext_dir),
                "pages": [0, 1],
                "min_size": 16,
                "stem": "customdoc",
            })
            self.assertEqual(res_ext["count"], 1)
            ext_file = Path(res_ext["files"][0])
            self.assertTrue(ext_file.exists())
            self.assertTrue(ext_file.name.startswith("customdoc_p001_img01"))

            # pdf_to_images with custom stem & subset pages
            img_dir = td_path / "page_imgs"
            res_img = run_worker({
                "tool": "pdf_to_images",
                "source": str(pdf),
                "output_dir": str(img_dir),
                "format": "png",
                "dpi": 72,
                "pages": [1],
                "stem": "customdoc",
            })
            self.assertEqual(len(res_img["files"]), 1)
            self.assertEqual(Path(res_img["files"][0]).name, "customdoc_p002.png")

    def test_per_monitor_display_calibration_and_preferences_ui(self) -> None:
        settings_h = (ROOT / "native" / "qt_shell" / "src" / "settings_store.h").read_text(encoding="utf-8")
        settings_cpp = (ROOT / "native" / "qt_shell" / "src" / "settings_store.cpp").read_text(encoding="utf-8")
        canvas_h = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.h").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        dialogs_cpp = (ROOT / "native" / "qt_shell" / "src" / "app_dialogs.cpp").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        editor_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")

        self.assertIn("struct DisplayCalibration", settings_h)
        self.assertIn("displayCalibrations", settings_h)
        self.assertIn("display_calibrations", settings_cpp)
        self.assertIn("std::clamp(diag, 6.0, 120.0)", settings_cpp)
        self.assertIn("computeEffectivePhysicalDpi", canvas_h)
        self.assertIn("monitorCalibrationKey", canvas_h)
        self.assertIn("inspectScreenDisplay", canvas_h)
        # Portrait orientation swap keeps rotated 16:9 monitors accurate.
        self.assertIn("if (info.physWpx < info.physHpx && aw > ah)", canvas_cpp)
        self.assertIn("computeEffectivePhysicalDpi(", canvas_cpp)

        for obj_name in (
            "displayMonitorCombo",
            "displayManualCheck",
            "displayInchSpin",
            "displayAspectCombo",
        ):
            self.assertIn(obj_name, dialogs_cpp)
        self.assertIn("editedCalibrations.clear()", dialogs_cpp)
        self.assertIn("applyDisplayCalibrationSetting(editedCalibrations)", dialogs_cpp)
        self.assertIn("tab->canvas()->setDisplayCalibrations(settings_.displayCalibrations())", mw_cpp)
        self.assertIn("ed->setDisplayCalibrations(map)", mw_cpp)
        self.assertIn("setDisplayCalibrations(SettingsStore().displayCalibrations())", editor_cpp)

    def test_p2_wave3b_ocr_deskew_artboard_hwpx_dock_and_save_policy(self) -> None:
        # 1. OCR deskew inverse rotation
        ocr_h = (ROOT / "native" / "qt_shell" / "src" / "ocr_worker" / "ocr_image_ops.h").read_text(encoding="utf-8")
        ocr_cpp = (ROOT / "native" / "qt_shell" / "src" / "ocr_worker" / "ocr_image_ops.cpp").read_text(encoding="utf-8")
        onnx_cpp = (ROOT / "native" / "qt_shell" / "src" / "ocr_worker" / "ocr_onnx_engine.cpp").read_text(encoding="utf-8")
        self.assertIn("float preprocessScan(RgbImage& img);", ocr_h)
        self.assertIn("void unrotateOcrItems(", ocr_h)
        self.assertIn("appliedDeskewDeg = mr.angleDeg;", ocr_cpp)
        self.assertIn("return appliedDeskewDeg;", ocr_cpp)
        self.assertIn("unrotateOcrItems(found, w, h, deskewDeg);", onnx_cpp)

        # 2. Editor Artboard Overview & Illustrator save policy
        editor_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")
        self.assertIn("artboardOverviewAction", editor_cpp)
        self.assertIn("editorArtboardOverview", editor_cpp)
        self.assertIn("refreshArtboardOverview()", editor_cpp)
        self.assertIn("RasterWorkerPool::instance().enqueueRenderBgra(", editor_cpp)
        self.assertIn("mustSeparateIllustrator", editor_cpp)
        self.assertIn("has_illustrator_data", editor_cpp)

        # 3. HWPX anchor_text, docked live preview panel & Annotation Manager jump
        ops_cpp = (ROOT / "native" / "qt_shell" / "src" / "editor_worker" / "editor_pdf_ops.cpp").read_text(encoding="utf-8")
        hwpx_h = (ROOT / "native" / "qt_shell" / "src" / "hwpx_editor_dialog.h").read_text(encoding="utf-8")
        hwpx_cpp = (ROOT / "native" / "qt_shell" / "src" / "hwpx_editor_dialog.cpp").read_text(encoding="utf-8")
        rt_h = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.h").read_text(encoding="utf-8")
        rt_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        ad_h = (ROOT / "native" / "qt_shell" / "src" / "annotation_dialog.h").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        self.assertIn('"anchor_text"', ops_cpp)
        self.assertIn("createHwpxEditorPanel(", hwpx_h)
        self.assertIn("hwpxDockedEditorPanel", hwpx_cpp)
        self.assertIn("locateTextAndHighlight", rt_h)
        self.assertIn("openDockedHwpxEditor", rt_h)
        self.assertIn("createHwpxEditorPanel(", rt_cpp)
        self.assertIn("cb.onJumpText =", rt_cpp)
        self.assertIn("onJumpText;", ad_h)
        self.assertIn("tab->openDockedHwpxEditor()", mw_cpp)

    def test_editor_worker_pdfa_embeds_standard_fonts_runtime(self) -> None:
        import json
        import subprocess
        import tempfile
        import pymupdf as fitz

        worker_exe = ROOT / "native" / "bin" / "qt_shell" / "leaflet-editor.exe"
        if not worker_exe.exists():
            self.skipTest("leaflet-editor.exe not built")

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            src = td_path / "unembedded_helv.pdf"
            out = td_path / "out_pdfa.pdf"
            doc = fitz.open()
            page = doc.new_page(width=400, height=400)
            page.insert_text((72, 100), "PDF/A font embedding test", fontsize=14, fontname="helv")
            doc.save(str(src))
            doc.close()

            proc = subprocess.run(
                [str(worker_exe)],
                input=json.dumps({
                    "source": str(src),
                    "output": str(out),
                    "operations": [],
                    "save_pdfa": True,
                    "title_hint": "FontTest",
                }).encode("utf-8"),
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                timeout=60,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout.decode("utf-8", "replace") + proc.stderr.decode("utf-8", "replace"))
            reply = json.loads(proc.stdout.decode("utf-8"))
            self.assertNotIn("error", reply, reply)
            self.assertEqual(reply.get("pdfa"), "PDF/A-2b")
            self.assertEqual(reply.get("unembedded_fonts", []), [])

            with fitz.open(str(out)) as pdf_out:
                xmp = pdf_out.get_xml_metadata()
                self.assertIn("<pdfaid:part>2</pdfaid:part>", xmp)
                self.assertIn("<pdfaid:conformance>B</pdfaid:conformance>", xmp)

                # Confirm /OutputIntents has /GTS_PDFA1
                cat_xref = pdf_out.pdf_catalog()
                oi_val = pdf_out.xref_get_key(cat_xref, "OutputIntents")
                self.assertNotEqual(oi_val[0], "null")
                oi_obj = pdf_out.xref_object(cat_xref)
                self.assertIn("/OutputIntents", oi_obj)

                # Confirm the font descriptor on page 0 embeds /FontFile2
                fonts = pdf_out[0].get_fonts(full=True)
                self.assertGreaterEqual(len(fonts), 1)
                found_fontfile2 = False
                for f in fonts:
                    fxref = f[0]
                    fd_key = pdf_out.xref_get_key(fxref, "FontDescriptor")
                    if fd_key[0] == "xref":
                        fd_xref = int(fd_key[1].split()[0])
                        ff_key = pdf_out.xref_get_key(fd_xref, "FontFile2")
                        if ff_key[0] == "xref":
                            found_fontfile2 = True
                self.assertTrue(found_fontfile2, f"Expected /FontFile2 in output fonts: {fonts}")

    def test_real_size_rulers_grid_and_version_1_44_0(self) -> None:
        import re

        settings_h = (ROOT / "native" / "qt_shell" / "src" / "settings_store.h").read_text(encoding="utf-8")
        settings_cpp = (ROOT / "native" / "qt_shell" / "src" / "settings_store.cpp").read_text(encoding="utf-8")
        canvas_h = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.h").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        rt_h = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.h").read_text(encoding="utf-8")
        rt_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        mw_h = (ROOT / "native" / "qt_shell" / "src" / "main_window.h").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        ed_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")

        self.assertIn("showRulers", settings_h)
        self.assertIn("showGrid", settings_h)
        self.assertIn('"show_rulers"', settings_cpp)
        self.assertIn('"show_grid"', settings_cpp)
        self.assertIn("setGridVisible", canvas_h)
        self.assertIn("activePageViewportRect", canvas_h)
        self.assertIn("cursorViewportMoved", canvas_h)
        self.assertIn("gridVisible_", canvas_cpp)
        self.assertIn("class CanvasRulerWidget", rt_cpp)
        self.assertIn("setRulersVisible", rt_h)
        self.assertIn("setGridVisible", rt_h)
        self.assertIn("syncRulers()", rt_cpp)
        self.assertIn("rulersAct_", mw_h)
        self.assertIn("gridAct_", mw_h)
        self.assertIn("rulersToggleAction", mw_cpp)
        self.assertIn("gridToggleAction", mw_cpp)
        self.assertIn("editorRulersToggleAction", ed_cpp)
        self.assertIn("editorGridToggleAction", ed_cpp)
        self.assertIn('addRibbonAction(QStringLiteral("rulers")', mw_cpp)
        self.assertIn('addRibbonAction(QStringLiteral("grid")', mw_cpp)
        self.assertIn("rulersAct_);", mw_cpp)
        self.assertIn("gridAct_);", mw_cpp)
        self.assertIn("commandBar->addAction(rulersAct);", ed_cpp)
        self.assertIn("commandBar->addAction(gridAct);", ed_cpp)

        prof_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_profile.cpp").read_text(encoding="utf-8")
        self.assertIn("panel.resize(840, 520);", prof_cpp)

        icons_txt = (ROOT / "native" / "qt_shell" / "src" / "fluent_icons.cpp").read_text(encoding="utf-8")
        defined_icons = set(re.findall(r'QLatin1String\("([a-z0-9_]+)"\)', icons_txt))
        used_icons: set[str] = set()
        for src_file in (ROOT / "native" / "qt_shell" / "src").rglob("*"):
            if src_file.suffix in (".cpp", ".h"):
                used_icons.update(
                    re.findall(r'fluentIcon\(QStringLiteral\("([a-z0-9_]+)"\)', src_file.read_text(encoding="utf-8"))
                )
        self.assertEqual(sorted(used_icons - defined_icons), [])

        meta_txt = (ROOT / "pdfeditor" / "meta.py").read_text(encoding="utf-8")
        iss_txt = (ROOT / "packaging" / "installer.iss").read_text(encoding="utf-8")
        m_meta = re.search(r'APP_VERSION\s*=\s*"([^"]+)"', meta_txt)
        m_iss = re.search(r'#define\s+MyAppVersion\s+"([^"]+)"', iss_txt)
        self.assertIsNotNone(m_meta)
        self.assertIsNotNone(m_iss)
        self.assertEqual(m_meta.group(1), m_iss.group(1))
        self.assertRegex(m_meta.group(1), r"^\d+\.\d+\.\d+$")

    def test_3_2_split_view_diff_annots_security_ui_wiring(self) -> None:
        rt_h = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.h").read_text(encoding="utf-8")
        rt_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        canvas_h = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.h").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        diff_h = (ROOT / "native" / "qt_shell" / "src" / "visual_diff_dialog.h").read_text(encoding="utf-8")
        sec_h = (ROOT / "native" / "qt_shell" / "src" / "security_sanitize_dialogs.h").read_text(encoding="utf-8")
        mw_h = (ROOT / "native" / "qt_shell" / "src" / "main_window.h").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        settings_cpp = (ROOT / "native" / "qt_shell" / "src" / "settings_store.cpp").read_text(encoding="utf-8")
        icons_txt = (ROOT / "native" / "qt_shell" / "src" / "fluent_icons.cpp").read_text(encoding="utf-8")

        for sym in (
            "enum class SplitMode",
            "secondaryCanvas",
            "setSplitMode",
            "annotSidebarWidget_",
            "exportAnnotationsSummary",
            "underlineSelection",
            "strikeoutSelection",
            "startAnnotDrawMode",
        ):
            self.assertIn(sym, rt_h + "\n" + rt_cpp)

        for sym in (
            "DrawAnnotRect",
            "DrawAnnotArrow",
            "DrawAnnotInk",
            "annotRectDrawn",
            "annotArrowDrawn",
            "annotInkDrawn",
        ):
            self.assertIn(sym, canvas_h + "\n" + canvas_cpp)

        self.assertIn("showVisualDiffDialog", diff_h)
        self.assertIn("computeVisualDiffOverlay", diff_h)
        self.assertIn("diffDuplicateAButton", diff_h)
        self.assertIn("diffVerticalSplitButton", diff_h)
        self.assertIn("diffSyncCheck", diff_h)
        self.assertIn("QStandardPaths::DocumentsLocation", diff_h)
        self.assertIn("setOrientation(", diff_h)
        self.assertIn("showPdfSanitizeDialog", sec_h)
        self.assertNotIn("showPdfSecurityDialog", sec_h)

        save_h = (ROOT / "native" / "qt_shell" / "src" / "windows_save_dialog.h").read_text(encoding="utf-8")
        save_cpp = (ROOT / "native" / "qt_shell" / "src" / "windows_save_dialog.cpp").read_text(encoding="utf-8")
        tools_h = (ROOT / "native" / "qt_shell" / "src" / "pdf_tools_dialogs.h").read_text(encoding="utf-8")
        annot_h = (ROOT / "native" / "qt_shell" / "src" / "annotation_dialog.h").read_text(encoding="utf-8")
        for sym in ("securityAction", "sourceEncrypted"):
            self.assertIn(sym, save_h)
        for sym in ("saveOptEncryptCheck", "saveOptDecryptCheck", "saveOptSecurityBox"):
            self.assertIn(sym, save_cpp)
        self.assertIn("security_action", tools_h)
        self.assertNotIn(", QLineEdit, QComboBox", annot_h)
        self.assertIn("addBookmarkRequested", canvas_h)
        self.assertIn("addBookmarkRequested", canvas_cpp)
        self.assertIn("addBookmarkRequested", rt_cpp)

        for sym in (
            "splitHorizAct_",
            "splitVertAct_",
            "sidebarAnnotAct_",
            "visualDiffAct_",
            "sanitizeAct_",
            "underlineAct_",
            "strikeoutAct_",
            "annotRectAct_",
            "annotArrowAct_",
            "annotInkAct_",
            "exportAnnotsAct_",
        ):
            self.assertIn(sym, mw_h + "\n" + mw_cpp)
        self.assertNotIn("securityAct_", mw_h + "\n" + mw_cpp)

        self.assertIn('"annotations"', settings_cpp)

        for icon in ("split_h", "split_v", "compare", "underline", "strikeout", "arrow", "ink", "lock", "shield"):
            self.assertIn(f'QLatin1String("{icon}")', icons_txt)

    def test_session_restore_prompt_banner_and_preference_wiring(self) -> None:
        ss_h = (ROOT / "native" / "qt_shell" / "src" / "settings_store.h").read_text(encoding="utf-8")
        ss_cpp = (ROOT / "native" / "qt_shell" / "src" / "settings_store.cpp").read_text(encoding="utf-8")
        mw_h = (ROOT / "native" / "qt_shell" / "src" / "main_window.h").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        dlg_cpp = (ROOT / "native" / "qt_shell" / "src" / "app_dialogs.cpp").read_text(encoding="utf-8")
        theme_cpp = (ROOT / "native" / "qt_shell" / "src" / "fluent_theme.cpp").read_text(encoding="utf-8")

        self.assertIn("cleanShutdown", ss_h)
        self.assertIn("sessionRestoreMode", ss_h)
        self.assertIn('"clean_shutdown"', ss_cpp)
        self.assertIn('"session_restore_mode"', ss_cpp)

        for sym in (
            "sessionRestoreBanner_",
            "sessionRestoreLabel_",
            "sessionRestoreAcceptBtn_",
            "sessionRestoreDismissBtn_",
            "pendingRestoreSession_",
            "applyRestoredSession",
            "showSessionRestoreBanner",
            "dismissSessionRestoreBanner",
        ):
            self.assertIn(sym, mw_h + "\n" + mw_cpp)

        self.assertIn("sessionRestoreCombo", dlg_cpp)
        self.assertIn("setSessionRestoreMode", dlg_cpp)
        self.assertIn("QFrame#sessionRestoreBanner", theme_cpp)
        self.assertIn('QFrame#sessionRestoreBanner[crash="true"]', theme_cpp)

    def test_3_1_2_image_replace_and_redaction_ui_wiring(self) -> None:
        ed_cpp = (ROOT / "native" / "qt_shell" / "src" / "native_editor.cpp").read_text(encoding="utf-8")
        canvas_h = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.h").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        ops_cpp = (ROOT / "native" / "qt_shell" / "src" / "editor_worker" / "editor_pdf_ops.cpp").read_text(encoding="utf-8")
        icons_txt = (ROOT / "native" / "qt_shell" / "src" / "fluent_icons.cpp").read_text(encoding="utf-8")

        for sym in ("objReplaceImgBtn", "dragRedactAct", "replaceSelectedImageObject", "replace_image_object", "redact_rect"):
            self.assertIn(sym, ed_cpp)
        for sym in ("DragRedact", "editRedactRectSelected", "objectReplaceImageRequested"):
            self.assertIn(sym, canvas_h + "\n" + canvas_cpp)
        for sym in ("applyReplaceImageObject", "applyRedactRect", "replace_image_object", "redact_rect"):
            self.assertIn(sym, ops_cpp)
        for icon in ("redact", "image_replace"):
            self.assertIn(f'QLatin1String("{icon}")', icons_txt)

    def test_feedback_quick_annot_fluent_context_ribbon_and_aero_snap(self) -> None:
        mw_h = (ROOT / "native" / "qt_shell" / "src" / "main_window.h").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")
        rt_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        canvas_h = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.h").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        ss_cpp = (ROOT / "native" / "qt_shell" / "src" / "settings_store.cpp").read_text(encoding="utf-8")
        chrome_h = (ROOT / "native" / "qt_shell" / "src" / "window_chrome.h").read_text(encoding="utf-8")
        chrome_cpp = (ROOT / "native" / "qt_shell" / "src" / "window_chrome.cpp").read_text(encoding="utf-8")

        for sym in ("highlightNoteAct_", "ribbonMenu_", "ribbonSlots_", "hiddenRibbonItems_", "applyRibbonVisibility"):
            self.assertIn(sym, mw_h + "\n" + mw_cpp)
        self.assertIn("hidden_ribbon_items", ss_cpp)
        self.assertIn("highlightSelectionWithNote", rt_cpp)
        self.assertIn("addQuickNoteAt", rt_cpp)
        for sym in (
            "highlightWithNoteRequested",
            "underlineSelectionRequested",
            "strikeoutSelectionRequested",
            "quickNoteAtRequested",
            "annotDrawModeRequested",
        ):
            self.assertIn(sym, canvas_h + "\n" + canvas_cpp)
        # Right-click context menu uses Fluent icons and includes Add Annotation submenu.
        ctx_src = canvas_cpp[canvas_cpp.index("void Dx12Canvas::contextMenuEvent"):canvas_cpp.index("void Dx12Canvas::keyPressEvent")]
        self.assertIn('trKo("주석 추가")', ctx_src)
        self.assertIn("fluentIcon(", ctx_src)
        # Aero Snap frame + WM_NCCALCSIZE.
        self.assertIn("enableWindowsAeroSnapFrame", chrome_h)
        self.assertIn("enableWindowsAeroSnapFrame", mw_cpp)
        self.assertIn("WM_NCCALCSIZE", chrome_cpp)

    def test_english_catalog_contexts_and_annot_manager_add_wiring(self) -> None:
        import xml.etree.ElementTree as ET
        from collections import Counter

        ts_path = ROOT / "pdfeditor" / "catalogs" / "leaflet_en.ts"
        qm_path = ROOT / "pdfeditor" / "catalogs" / "leaflet_en.qm"
        self.assertTrue(ts_path.is_file())
        self.assertTrue(qm_path.is_file())

        root = ET.parse(ts_path).getroot()
        ko_msgs: dict[str, str] = {}
        ko_counts: Counter[str] = Counter()
        pat_non_regex: list[str] = []
        for ctx in root.findall("context"):
            name = ctx.findtext("name")
            for msg in ctx.findall("message"):
                src = msg.findtext("source") or ""
                tr = msg.findtext("translation") or ""
                if name == "LeafletKorean":
                    ko_counts[src] += 1
                    ko_msgs[src] = tr
                elif name == "LeafletPattern" and not (src.startswith("^") and src.endswith("$")):
                    pat_non_regex.append(src)

        self.assertEqual(pat_non_regex, [], f"Misplaced non-regex entries in LeafletPattern: {pat_non_regex[:5]}")
        dups = [k for k, v in ko_counts.items() if v > 1]
        self.assertEqual(dups, [], f"Duplicate LeafletKorean entries: {dups[:5]}")

        for key in (
            "주석 추가",
            "여기에 메모 추가...",
            "하이라이트 + 메모 추가...",
            "자유 필기 (잉크)",
            "사각형 주석",
            "화살표 주석",
            "리본 메뉴",
            "파일 열기",
            "두 쪽 보기",
            "메모 추가...",
            "사각형",
            "화살표 / 선",
            "자유 필기",
            "종료",
        ):
            self.assertIn(key, ko_msgs, f"Missing LeafletKorean translation for {key!r}")
            self.assertTrue(ko_msgs[key].strip(), f"Empty translation for {key!r}")
            self.assertNotEqual(ko_msgs[key], key, f"Untranslated entry for {key!r}")

        # Verify Annotation Manager creation UI & Freehand Ink cursor/banner wiring.
        ad_h = (ROOT / "native" / "qt_shell" / "src" / "annotation_dialog.h").read_text(encoding="utf-8")
        rt_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        for sym in ("addBtn_", "addNoteInteractive", "startDrawFromManager", "onStartDraw", "currentPage"):
            self.assertIn(sym, ad_h)
        self.assertIn("cb.onStartDraw =", rt_cpp)
        self.assertIn("cb.currentPage =", rt_cpp)
        self.assertIn("Dx12Canvas::EditOverlayMode::DrawAnnotInk", rt_cpp)
        self.assertIn("updateDefaultCursor()", canvas_cpp)

    def test_annot_delete_fallback_hit_test_and_restore_banner_auto_dismiss(self) -> None:
        import xml.etree.ElementTree as ET

        ops_cpp = (ROOT / "native" / "qt_shell" / "src" / "editor_worker" / "editor_pdf_ops.cpp").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        rt_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")
        ad_h = (ROOT / "native" / "qt_shell" / "src" / "annotation_dialog.h").read_text(encoding="utf-8")
        mw_h = (ROOT / "native" / "qt_shell" / "src" / "main_window.h").read_text(encoding="utf-8")
        mw_cpp = (ROOT / "native" / "qt_shell" / "src" / "main_window.cpp").read_text(encoding="utf-8")

        self.assertIn("findMatchingAnnot", ops_cpp)
        self.assertIn('"annot_type"', ops_cpp)
        self.assertIn("삭제할 주석을 찾을 수 없습니다.", ops_cpp)
        self.assertIn("adjusted(-5.0, -5.0, 5.0, 5.0)", canvas_cpp)
        self.assertIn("annot_type", rt_cpp)
        self.assertIn("annot_type", ad_h)
        self.assertIn("secondaryCanvas_, &Dx12Canvas::annotDeleteRequested", rt_cpp)
        self.assertIn("secondaryCanvas_, &Dx12Canvas::annotEditRequested", rt_cpp)
        self.assertIn("initializingSession_", mw_h)
        open_idx = mw_cpp.index("bool MainWindow::openDocument(")
        open_body = mw_cpp[open_idx:mw_cpp.index("void MainWindow::onOpenDialog(")]
        self.assertIn("dismissSessionRestoreBanner(true);", open_body)
        self.assertIn("dismissSessionRestoreBanner(false);", open_body)

        root = ET.parse(ROOT / "pdfeditor" / "catalogs" / "leaflet_en.ts").getroot()
        ko_ctx = next(c for c in root.findall("context") if c.findtext("name") == "LeafletKorean")
        ko_keys = {m.findtext("source") or "" for m in ko_ctx.findall("message")}
        self.assertIn("삭제할 주석을 찾을 수 없습니다.", ko_keys)
        self.assertIn("선택한 주석(%1)을 삭제할까요?", ko_keys)

    def test_in_place_single_page_refresh_avoids_full_rerender_flicker(self) -> None:
        canvas_h = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.h").read_text(encoding="utf-8")
        canvas_cpp = (ROOT / "native" / "qt_shell" / "src" / "dx12_canvas.cpp").read_text(encoding="utf-8")
        rt_cpp = (ROOT / "native" / "qt_shell" / "src" / "reader_tab.cpp").read_text(encoding="utf-8")

        for sym in ("updateDocumentInPlace", "evictPageResources", "dirtyPages_"):
            self.assertIn(sym, canvas_h)
            self.assertIn(sym, canvas_cpp)

        reload_idx = rt_cpp.index("bool ReaderTab::reloadEditedPdf(")
        reload_body = rt_cpp[reload_idx:rt_cpp.index("bool ReaderTab::startHwpxConversion(")]
        self.assertIn("canvas_->updateDocumentInPlace(renderPdfPath_, info, editedPage);", reload_body)
        self.assertIn("secondaryCanvas_->updateDocumentInPlace(renderPdfPath_, info, editedPage);", reload_body)

        undo_idx = rt_cpp.index("bool ReaderTab::undoReaderAnnotation()")
        undo_body = rt_cpp[undo_idx:rt_cpp.index("bool ReaderTab::redoReaderAnnotation()")]
        redo_idx = rt_cpp.index("bool ReaderTab::redoReaderAnnotation()")
        redo_body = rt_cpp[redo_idx:rt_cpp.index("bool ReaderTab::saveReaderAnnotations()")]
        self.assertIn("reloadEditedPdf(targetPdf, changedPage, &reloadErr)", undo_body)
        self.assertIn("reloadEditedPdf(targetPdf, changedPage, &reloadErr)", redo_body)

    def test_embedded_home_previews_epub_hwpx_hwp(self) -> None:
        import ctypes
        import io
        import tempfile
        import zipfile
        from ctypes import wintypes
        from PIL import Image
        from tests.test_native_runtime_regressions import run_native_self_test

        def png_bytes(rgb: tuple[int, int, int], size: tuple[int, int] = (480, 640)) -> bytes:
            buf = io.BytesIO()
            Image.new("RGB", size, rgb).save(buf, format="PNG")
            return buf.getvalue()

        def write_ole_hwp(path: Path, prv_image: bytes | None) -> None:
            ole32 = ctypes.oledll.ole32
            STGM_CREATE = 0x00001000
            STGM_READWRITE = 0x00000002
            STGM_SHARE_EXCLUSIVE = 0x00000010
            stg = ctypes.c_void_p()
            hr = ole32.StgCreateDocfile(
                str(path),
                STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE,
                0,
                ctypes.byref(stg),
            )
            self.assertEqual(hr, 0)

            def get_vtable(obj_ptr: ctypes.c_void_p):
                vptr = ctypes.cast(obj_ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
                return vptr

            release_proto = ctypes.WINFUNCTYPE(wintypes.ULONG, ctypes.c_void_p)
            create_stream_proto = ctypes.WINFUNCTYPE(
                ctypes.c_long,
                ctypes.c_void_p,
                wintypes.LPCWSTR,
                wintypes.DWORD,
                wintypes.DWORD,
                wintypes.DWORD,
                ctypes.POINTER(ctypes.c_void_p),
            )
            write_proto = ctypes.WINFUNCTYPE(
                ctypes.c_long,
                ctypes.c_void_p,
                ctypes.c_void_p,
                wintypes.ULONG,
                ctypes.POINTER(wintypes.ULONG),
            )
            commit_proto = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, wintypes.DWORD)

            stg_vt = get_vtable(stg)
            create_stream = create_stream_proto(stg_vt[3])
            commit_stg = commit_proto(stg_vt[9])
            release_stg = release_proto(stg_vt[2])
            try:
                if prv_image is not None:
                    stm = ctypes.c_void_p()
                    shr = create_stream(
                        stg,
                        "PrvImage",
                        STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE,
                        0,
                        0,
                        ctypes.byref(stm),
                    )
                    self.assertEqual(shr, 0)
                    stm_vt = get_vtable(stm)
                    write_stm = write_proto(stm_vt[4])
                    release_stm = release_proto(stm_vt[2])
                    try:
                        written = wintypes.ULONG(0)
                        whr = write_stm(stm, prv_image, len(prv_image), ctypes.byref(written))
                        self.assertEqual(whr, 0)
                        self.assertEqual(written.value, len(prv_image))
                    finally:
                        release_stm(stm)
                self.assertEqual(commit_stg(stg, 0), 0)
            finally:
                release_stg(stg)

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            container = (
                '<?xml version="1.0" encoding="UTF-8"?>'
                '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
                '<rootfiles><rootfile full-path="OEBPS/content.opf" '
                'media-type="application/oebps-package+xml"/></rootfiles></container>'
            )

            epub3 = root / "book3.epub"
            with zipfile.ZipFile(epub3, "w") as z:
                z.writestr("mimetype", "application/epub+zip")
                z.writestr("META-INF/container.xml", container)
                z.writestr(
                    "OEBPS/content.opf",
                    '<?xml version="1.0" encoding="UTF-8"?>'
                    '<package version="3.0" xmlns="http://www.idpf.org/2007/opf">'
                    '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>E3</dc:title></metadata>'
                    '<manifest>'
                    '<item id="cov" href="images/cover.png" media-type="image/png" properties="cover-image"/>'
                    '<item id="ch1" href="ch1.xhtml" media-type="application/xhtml+xml"/>'
                    '</manifest><spine><itemref idref="ch1"/></spine></package>',
                )
                z.writestr("OEBPS/images/cover.png", png_bytes((220, 40, 40)))
                z.writestr(
                    "OEBPS/ch1.xhtml",
                    '<html xmlns="http://www.w3.org/1999/xhtml"><body><p>Hello EPUB 3</p></body></html>',
                )

            epub2 = root / "book2.epub"
            with zipfile.ZipFile(epub2, "w") as z:
                z.writestr("mimetype", "application/epub+zip")
                z.writestr("META-INF/container.xml", container)
                z.writestr(
                    "OEBPS/content.opf",
                    '<?xml version="1.0" encoding="UTF-8"?>'
                    '<package version="2.0" xmlns="http://www.idpf.org/2007/opf">'
                    '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
                    '<dc:title>E2</dc:title><meta content="cover-page" name="cover"/></metadata>'
                    '<manifest>'
                    '<item id="cover-page" href="text/cover.xhtml" media-type="application/xhtml+xml"/>'
                    '<item id="cov-img" href="images/front.png" media-type="image/png"/>'
                    '<item id="ch1" href="text/ch1.xhtml" media-type="application/xhtml+xml"/>'
                    '</manifest><spine><itemref idref="cover-page"/><itemref idref="ch1"/></spine></package>',
                )
                z.writestr(
                    "OEBPS/text/cover.xhtml",
                    '<html xmlns="http://www.w3.org/1999/xhtml"><body>'
                    '<img src="../images/front.png" alt="cover"/></body></html>',
                )
                z.writestr("OEBPS/images/front.png", png_bytes((30, 170, 70)))
                z.writestr(
                    "OEBPS/text/ch1.xhtml",
                    '<html xmlns="http://www.w3.org/1999/xhtml"><body><p>Hello EPUB 2</p></body></html>',
                )

            epub_no_cover = root / "nocover.epub"
            with zipfile.ZipFile(epub_no_cover, "w") as z:
                z.writestr("mimetype", "application/epub+zip")
                z.writestr("META-INF/container.xml", container)
                z.writestr(
                    "OEBPS/content.opf",
                    '<?xml version="1.0" encoding="UTF-8"?>'
                    '<package version="3.0" xmlns="http://www.idpf.org/2007/opf">'
                    '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>NC</dc:title></metadata>'
                    '<manifest><item id="ch1" href="ch1.xhtml" media-type="application/xhtml+xml"/></manifest>'
                    '<spine><itemref idref="ch1"/></spine></package>',
                )
                z.writestr(
                    "OEBPS/ch1.xhtml",
                    '<html xmlns="http://www.w3.org/1999/xhtml"><body><p>Text only EPUB</p></body></html>',
                )

            hwpx = root / "sample.hwpx"
            with zipfile.ZipFile(hwpx, "w") as z:
                z.writestr("mimetype", "application/hwp+zip")
                z.writestr("Preview/PrvImage.png", png_bytes((35, 95, 220)))

            hwp = root / "sample.hwp"
            write_ole_hwp(hwp, png_bytes((235, 130, 25)))

            hwp_no_preview = root / "nopreview.hwp"
            write_ole_hwp(hwp_no_preview, None)

            data = run_native_self_test(
                "embedded_preview",
                [str(epub3), str(epub2), str(epub_no_cover), str(hwpx), str(hwp), str(hwp_no_preview)],
                timeout=60,
            )
            self.assertTrue(data.get("ok"), data)


if __name__ == "__main__":
    unittest.main()
