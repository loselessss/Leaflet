# Leaflet 설계 계획 및 로드맵

최종 정리: 2026-12-27 · 기준 버전: `1.43.2` (개발 중: `1.43.3`)

이 문서는 Leaflet의 **불변 설계 원칙**, **버전별 주요 마일스톤 완료 이력**, **향후 개발 로드맵**, **세부 기능 설계 계획**을 하나로 통합해 관리합니다.
현재 제공 기능 안내는 [README.md](../../README.md), 버전별 상세 변경 내역은 [CHANGELOG.md](../releases/CHANGELOG.md)를 기준으로 합니다.

## 1. 핵심 설계 원칙 및 불변 제약

- **프로세스 격리 원칙 (한 파일은 한 작업 모드만 소유)**
  - 리더(`leaflet-qt.exe`), 편집기(`leaflet-editor.exe`), OCR 워커(`leaflet-ocr.exe`), GPU 장면 컴파일 워커(`leaflet-gpu-scene-worker.exe`), CPU 래스터 워커(`--raster-worker`)는 독립 OS 프로세스로 동작합니다.
  - 같은 파일을 두 편집 모드가 동시에 소유하지 않습니다. 모드 전환 시 대상 프로세스의 열기 성공을 확인한 뒤 원래 탭을 닫으며, 실패·시간 초과 시 원래 창을 유지합니다.
- **안전한 저장과 재생 가능한 실행 취소**
  - 저장은 항상 임시/새 파일에 완료한 뒤 성공 시에만 원본을 교체합니다.
  - undo/redo는 원본 문서 상태 기준의 재생 가능한 연산 목록으로 유지합니다.
- **PDF 텍스트 편집 범위**
  - 리플로우 워드 프로세서가 아니며 원본 줄·박스 안에서 교체합니다. 폰트 대체로 인한 미세한 외관 차이를 허용하고, 스캔본 편집은 OCR 좌표와 배경 정리에 의존하며 검색 가능한 텍스트 레이어를 유지합니다.
- **오프라인 기본 경로 및 경량화**
  - 기본 OCR 경로는 오프라인으로 동작하며 무거운 옵션 엔진(PaddleOCR-VL 등)은 필수 시작 의존성으로 두지 않습니다.
  - 대용량 PDF는 보이는 영역과 인접 페이지 중심으로만 렌더링·캐시하여 메모리 상한을 지킵니다.
- **보안·플랫폼·프로젝트 범위**
  - 암호화 PDF 제한 플래그와 암호 처리를 존중하며 우회하지 않습니다.
  - 파일 연결 등록은 사용자별(`HKCU`)로 유지하며 사용자 동의 없이 Windows 기본 PDF 앱을 변경하지 않습니다.
  - Leaflet은 독립 프로젝트로 유지하며 외부 응용 프로그램 모듈을 엔트리 포인트나 설정(`~/.spdf.json`)에 섞지 않습니다.

## 2. 버전별 주요 마일스톤 완료 이력

| 버전 | 주요 완료 내용 |
|---|---|
| `v0.1 ~ v1.17` | 초기 PDF 뷰어, 썸네일 사이드바, 텍스트 선택·복사·검색, RapidOCR / PaddleOCR-VL / Claude API 어댑터 구조, 일반·스캔본 텍스트 편집, 페이지 회전·삭제·순서 변경·병합·분할 |
| `v1.18 ~ v1.21` | 독립 읽기 창 / 편집 창 OS 프로세스 분리(`1.18.0`, `1.20.0`), 별도 페이지 구성 창(`1.19.0`), OpenGL 부분 타일 합성(64 MiB 상한), 시작 메뉴 리더·편집기 진입점 분리(`1.21.0`) |
| `v1.22 ~ v1.27` | D3D11/DXGI/Direct2D 네이티브 GPU 표면 도입, 벡터 경로·원본 glyph 윤곽·클리핑·단색/소프트 마스크·격리 투명도 그룹·선 스타일 GPU 렌더링 확장 |
| `v1.29 ~ v1.37` | `CPU island` 부분 래스터 보정(`18bdbfc8`) 및 윤곽선 누락 글리프 GPU 보존(`e375167e`), `GlobalMemoryStatusEx`·`QueryVideoMemoryInfo` 기반 자동 RAM/VRAM 캐시 예산 및 VRAM 압박 대응, 장면 메모리 상한·GPU 장면 SQLite 디스크 캐시·원본 이미지 공유, 편집 아트보드 1단계(`1.36.0`), Rust CPU 장면 컴파일러 및 DX12 Compute 타일 렌더러 기반 구축(`1.37.0+`) |
| `v1.40 ~ v1.41.5` | DX12 Async Copy/Compute 큐 분리, DirectStorage 스크래치, HWP/HWPX 열람(`rhwp.exe`), 다국어(한국어/English) UI, 배포 경량화(PyQt5 런타임 제거 및 미사용 바이너리 제외), CPU 워커 풀 분산 |
| `v1.41.6 ~ v1.41.7` | 탭·활성 탭·창 위치·문서별 읽기 위치 세션 복원, 암호화 PDF 열람(CPU 익명 파이프), Fluent UI 페이지 구성기·주석·북마크·OCR·편집기 기능 복원, 프레젠테이션 복귀 및 확대/축소/이동 부분 공백 수정 |
| `v1.41.8` | Windows 배터리 절약 모드·저전력 GPU·EcoQoS 및 실시간 4단계 전원 표시, 데이터 요금제(종량제·테더링) 자동 업데이트 차단 및 다운로드 안내, 정밀 터치패드 스크롤·핀치 줌·마우스 사이드 버튼·탭 조작 개선(`Ctrl+Tab`/휠 클릭 닫기), 첫 화면 즐겨찾기 순서 드래그 이동 및 메뉴 동기화, 평면 상태 표시줄·회색조 탭 닫기·검색창 아이콘 정렬·정상 종료 탭 정리, Direct2D `SceneCommand` 패딩 정리 및 DX12 하이브리드(AoS/SoA) 실측 확정 |
| `v1.42.0` | 암호화 PDF GPU 직접 렌더링 및 Windows CNG `AES-256-GCM` 암호화 디스크 캐시, 독립 네이티브 편집/도구 워커(`leaflet-editor.exe ~180 KB`, `--daemon`) 및 오프라인 OCR 워커(`leaflet-ocr.exe ~120 KB`, `onnxruntime.dll` C API) 전환, PyInstaller 제거 및 배포본 약 71% 경량화(`464 MiB → 135 MiB`), 리더 기반 Fluent 편집기(`EditorWindow`)·직접 캔버스 편집·스캔 배경 정리·Fluent OCR 미리보기 작업 공간(장별 밝기/대비 보정), 한국어 Windows MSVC/Ninja 증분 빌드 수정 |
| `v1.43.0` | PDF 양식(AcroForm) 직접 입력·저장(한글 CJK 자동 글꼴 `LflKor` 등록·여러 줄 텍스트·체크박스·라디오·드롭다운·목록 상자, 양식 배너·강조 토글) 및 서명/도장 삽입(펜 직접 그리기·이미지 배경 자동 투명화/여백 자르기·보관함·실시간 GPU 배치 미리보기·리더/편집기 실행 취소 연동), 원래 GitHub 업데이터 복원(언어별 Markdown 릴리스 노트·SHA-256 검증·스트리밍 다운로드·진행률/속도/릴리스 페이지·백그라운드 다운로드 및 종료 시 무음 설치), PyQt5 잔여 기능 전면 복원(리더 비파괴 주석 세션 및 실행 취소/다시 실행/저장 확인, HWPX 본문·표 셀·메모 직접 편집, 편집기 인라인 텍스트/글꼴 파일/색상 편집, 기존 PDF 이미지 및 사각형·이미지 개체 배치·자석 정렬·mm 속성 패널, 한/영 도움말·`trKo` 209개 UI 문자열 및 `leaflet_ko.qm`/`leaflet_en.qm`·`SPDF_UI_LANGUAGE`, 스캔 PDF 검색 OCR 안내 배너·회전 보정 썸네일 필터, 실시간 렌더러/캐시 설정 메뉴, SHA-256 연동 주석 사이드카 자동저장, 리더↔편집기 핸드오프 확인 및 원본 경로 새로고침, 회전 페이지 `crop_pages` 역회전 버그 수정), `main_window.cpp` 모듈 분리(`reader_tab.h/.cpp`, `print_dialog.cpp`, `app_dialogs.cpp`), 편집 권한 기반 `/Encrypt` 판별 수정, 동일 창 탭 단위 편집기 전환(상단 탭 바 유지·닫기 시 적용/미적용/취소 3버튼 확인)·더블클릭 캔버스 인라인 텍스트 편집(무팝업)·아이콘 전용 편집기/구성기 리본 통일·구성기 카드 레이아웃 및 실제 파일명 표시 수정, PDF/A 규격 감지·슬림 읽기 전용 보호 배너(`편집 사용` 잠금 해제)·한국어 기본 로캘 감지 및 PDF/A-2b 저장(sRGB ICC 출력 의도·비압축 XMP 메타데이터·암호화 차단), 편집 제한 원인 상세 안내(소유자 암호 방식·허용/제한 권한), 전체 한/영 UI·워커 번역 완료(`trKo` 920+건·`leaflet_en.ts`/`leaflet_ko.ts` 보강·`QColorDialog`/`&` 표준 버튼·`test_native_i18n_coverage.py`), GPU 테스트 6종 `PyQt5` 의존성 제거·활성 복구 및 네이티브 회귀 테스트(`test_native_ui_parity.py`, `test_native_editor_cpp.py`, `test_embedded_mode.py`) 확장, CI 테스트 러너 UTF-8 출력 고정 |
| `v1.43.1` | 비모달 **주석 관리 창** 전면 개편(검색·유형 필터·4열 정렬·상세 패널·4페이지 점진 로딩·작성자 `/T` 및 마크업 원문 `quote` 추출·마크업 코멘트 수정·실행 취소/다시 실행/저장), **읽기 순서로 복사** 확장(선택 없는 현재 페이지 전체 복사·재귀 XY-Cut 전폭 제목/초록 다단 정렬·`FZ_PERMISSION_COPY` 준수), **페이지 구성기** 확장(지연 썸네일·외부 PDF 드래그 앤 드롭 삽입 및 `insert_pdf at=0`·`duplicate_pages`·순서 뒤집기·선택 메뉴·우클릭 메뉴·단축키), 다페이지 검색 UI 프리징 수정(단일 문서 오픈 4페이지 청크 `leaflet_pdf_search_open/chunk/close`·단일 스레드 직렬화·원자적 취소·진행률) 및 **썸네일 붉은색(`#e22132`) 검색 박스 + 클릭한 박스 위치 이동** 복원 |
| `v1.43.2` | 다중 적중 PDF 검색 시 즉시 종료되던 `fz_search_stext_page` `hit_mark` 스택 버퍼 오버플로우 수정, `ThumbnailList` 세로 긴 페이지 무한 재귀 스택 오버플로(`0xC00000FD`) 수정, 검색 필터 썸네일 공백/선택 점프/디바운스 Enter/연속 스크롤 페이지 갱신/1페이지 청크 수정, 서명·도장 캔버스 배치 복구, 암호화 PDF 복사·인쇄 권한 차단, 인쇄 취소 부분 출력 방지, `RasterWorkerPool::shutdown()` 종료 대기 수정, `WM_DPICHANGED` HiDPI 복원, `PdfBridge::isEncrypted` 메타데이터 캐싱, 격리 크래시 가드(`tests/test_native_crash_guard.py`) 및 MSVC ASan 검증 스크립트(`tools/build/test_native_asan.bat`) 추가 |

## 3. 향후 개발 로드맵 (미완료 과제)

### 최우선 안정화 — 네이티브 Qt 6 전수검사 결과 (1.43.2+)

`v1.43.1` 기준 전수검사에서 확인된 버그·데이터 유실·프리징·패리티 누락·테스트 사각지대입니다(검색 썸네일 공백/필터 점프/Enter 스테일 적중/연속 스크롤 페이지 갱신/1페이지 청크 수정은 `1.43.2` 작업 트리에 선반영).

#### P0 — 치명적 버그·데이터 유실·프리징·보안 (15건)

- [x] **서명/도장 캔버스 배치 완전 먹통** (`dx12_canvas.cpp:3012-3015`, `native_editor.cpp:587-592, 1886-1890, 1925-1927`, `reader_tab.cpp:1067-1077`): `mouseReleaseEvent`가 `stampRectSelected`를 emit하기 전에 `setEditOverlayMode(None)`을 호출해 `hasPendingStamp`가 즉시 `false`로 초기화되던 문제를 emit 우선 순서로 수정함.
- [ ] **리더 미저장 주석/사이드카 활성 시 작업 결과 유실** (`main_window.cpp:1528-1540`, `reader_tab.cpp:1022-1091, 1639-1690, 2131-2145, 2291, 2349, 2404-2459, 2490-2538`): 미저장 주석·사이드카 활성 시 `renderPdfPath_`가 임시 `annot_N.pdf`를 가리키는데, 이 상태에서 페이지 구성기·문서 OCR·양식 입력·서명·책갈피 편집을 실행하면 임시 파일에만 쓰인 뒤 `reloadFromDiskPreservingView()` 또는 다음 주석 리플레이·탭 닫기 시 100% 증발.
- [ ] **`do_garbage = 3` Xref 재번호화로 인한 주석 수정/삭제·편집기 Undo(>20회)·복구·저장 폴백 깨짐** (`editor_pdf_ops.cpp:250, 275-282, 1787-1792, 2449-2499, 3056-3075, 3117-3126, 3830-3833`, `reader_tab.cpp:2094-2170`, `annotation_dialog.h:352, 455-486`, `native_editor.cpp:620-628, 675, 722-730, 1945-1990`): `annot_N.pdf`/`rev_N.pdf` 저장 시 `do_garbage = 3`으로 xref가 재번호화되어, 그 xref로 기록된 `edit_note`·`delete_annot`·양식·기존 이미지 이동/삭제 연산을 원본(`annotSourceCopy_`/`sourceCopy`)에 리플레이하면 매칭 실패하거나 엉뚱한 개체를 수정·삭제함.
- [ ] **암호 보호 PDF 편집기·구성기·OCR·PDF 도구 전반 실패** (`pdf_bridge.cpp:192-196`, `native_editor.cpp:147-151, 616-628, 1668, 2131-2142`, `page_organizer_dialog.h:363, 576, 616, 714, 857, 900`, `ocr_dialog.cpp:181, 804`, `pdf_tools_dialogs.h:68-107`, `editor_pdf_ops.cpp:250, 3245, 3300`): 임시 경로(`original.pdf`/`source.pdf`/`rev_N.pdf`)로 암호가 전파되지 않고 `runEditorWorkerSync`가 `password`를 전달하지 않으며, `merge`·`pdf_to_images`는 `authenticateIfProvided()`를 호출하지 않음.
- [ ] **GUI 스레드 `PdfBridge::mu_` 경합 및 `paintEvent` 내 비캐시 디스크 오픈 프리징** (`scene_service.cpp:229`, `mupdf_path.cpp:173-196`, `dx12_canvas.cpp:2357, 2402, 2837, 3105`, `annotation_dialog.h:352`, `print_dialog.cpp:365-456`, `reader_tab.cpp:1666`, `pdf_tools_dialogs.h:90`): `PdfBridge::isEncrypted` 파일 메타데이터 기반 캐시 + 별도 `encMu_`는 **수정 완료**(`1.43.2`). 잔여: 링크 호버(`pageLinks`), 주석 관리 로딩, 인쇄 전체 동기 래스터, `runEditorWorkerSync`(`waitForFinished`) 메인 스레드 차단.
- [x] **`RasterWorkerPool::shutdown()` 종료 시 무한 대기(Hang)** (`raster_pool.cpp:577-604, 800-835`, `main.cpp:151-153`): `activeProcs_`로 실행 중 프로세스 핸들을 추적해 `shutdown()` 시 종료 신호를 보내고, `mutex_` 보유 중 `stopProcess()` 호출을 제거함.
- [ ] **임베디드 편집기 단축키 충돌 및 숨겨진 리더 탭 오작동** (`main_window.cpp:558-560, 580-930, 990-1017, 2000-2031, 2719-2728`, `native_editor.cpp:1442-1444, 1478-1721, 2069`): `MainWindow::syncToolbar()`가 `inEditor`일 때 조기 반환하며 `WindowShortcut`을 비활성화하지 않아 `Ctrl+W`, `Ctrl+Shift+S`, `Ctrl+=/-`, `Ctrl+0/9/1`, `Ctrl+[/]`, `Ctrl+Shift+B`, `Esc`가 모호한 단축키 충돌을 일으키고 `PageUp/Down`·`Ctrl+F/H/M/B`는 숨은 `ReaderTab`을 조작함.
- [x] **암호화 PDF 복사·인쇄 권한 우회** (`mupdf_path.cpp:646-700, 950-1052, 1384-1388`, `dx12_canvas.cpp:1090-1112`, `print_dialog.cpp:128-508`): `leaflet_pdf_select_text`/`word_at`에 `FZ_PERMISSION_COPY` 검사 추가, `leaflet_pdf_has_permission` export 및 `PdfBridge::canCopy`/`canPrint` 연동, `copyReadingOrderSelection()`의 `selectedText_` 폴백 제거, `printCurrentDocument()` `FZ_PERMISSION_PRINT` 차단 완료.
- [x] **인쇄 취소 시 부분 인쇄물 그대로 출력** (`print_dialog.cpp:437-441`): `painter.end()` 전에 `targetPrinter->abort()`를 먼저 호출하도록 순서 수정 완료.
- [ ] **`wrapExistingContentsWithSaveRestore`의 $O(N^2)$ 중첩 `q...Q` 폭증 및 PDF 손상** (`editor_pdf_ops.cpp:587-612, 626-636, 1665-1688, 2322-2338`): OCR 박스·오버레이마다 기존 모든 `/Contents` 스트림을 반복 `q...Q` 래핑해 $N$개 OCR 시 스트림 0이 $N$중 중첩(뷰어 그래픽스 스택 오버플로우 및 멀티 스트림 경계 블록 손상).
- [ ] **편집기 내 페이지 구성기 리베이스 후 `saveInPlace` 폴백 유실 & 복구 로그 오염** (`native_editor.cpp:722-730, 1301-1317`): 구성기 적용 후 폴백 저장 시 원본 기준 리플레이로 구성기 변경 전면 유실 및 `recoveryPath` 미정리.
- [ ] **페이지 구성기 `IconMode + Snap + InternalMove` 드래그 불일치 및 `rowsMoved` 내부 `list->clear()` 위험** (`page_organizer_dialog.h:496-507, 616-624, 830-845`): 모델 행 재배열 오동작 + 드래그 스택 중 동기 워커/`list->clear()` 호출 + 실패 시 UI 롤백 누락.
- [ ] **HWPX 편집기 저장 손상 및 미적용 수정 유실** (`editor_pdf_ops.cpp:2684-2691, 2742-2837, 3677-3707`, `hwpx_editor_dialog.cpp:250-275, 302-396, 455-460`, `main_window.cpp:1915-1922`, `reader_tab.cpp:2490-2491`): 다문단 메모 저장 시 줄 중복, 메모 삭제 시 `<fieldEnd>` 고아 태그 잔존, `<hp:t>` 자식 태그(`<hp:tab/>` 등) 손상·숫자 엔티티 이중 이스케이프, 삭제+추가 시 `fieldid` 충돌, 항목별 적용 버튼 미클릭 시 수정 유실, 저장 후 `reloadFromDiskPreservingView`가 `isHwpx_`에서 조기 반환해 미리보기 미갱신.
- [ ] **`setPageBleed`·`canvas_size`의 회전(`90°/270°`)·크롭 페이지 좌표 깨짐** (`editor_pdf_ops.cpp:1444-1467, 3049-3060`): 회전·비원점 CropBox를 무시하고 `[0,0,w,h]`로 강제 덮어쓰기.
- [x] **`WM_DPICHANGED` 가로채기로 멀티 모니터 HiDPI 스케일링 깨짐** (`main_window.cpp:388-399`): `SetWindowPos` 및 `return true` 가로채기를 제거해 Qt 6 기본 DPI 스케일링으로 통과시키고 캔버스 갱신만 예약하도록 수정 완료.

#### P1 — 기능·동기화·메모리·인프라·내장 모드 버그

- **편집기 · 도구 · 양식 · 서명 · HWPX**
  - [ ] 저장 옵션 `illustrator_compatible` 플래그 반전 수정 (`pdf_tools_dialogs.h:455, 510-512`, `editor_pdf_ops.cpp:3789-3792` — 체크 시 Illustrator `PieceInfo`가 제거되지 않음)
  - [ ] 인라인 텍스트 편집 버그 수정 (`native_editor.cpp:870-873, 906, 2248-2253`, `editor_pdf_ops.cpp:3149-3152, 3169-3175, 3739-3750` — 크기/내장 글꼴만 변경 시 조기 반환 무시, 컬러 텍스트 검정 강제 덮어쓰기, 확대 시 기존 박스 너비 자동 축소 및 세로 텍스트 `4pt` 붕괴)
  - [ ] 편집기 내 문서 OCR 일괄 적용 및 OCR 창 안전성 수정 (`native_editor.cpp:1668-1674`, `ocr_dialog.cpp:674-681, 702-703, 729-778, 813-818` — 페이지 수만큼 반복 저장/리로드/Undo 슬롯 소진, 실행 중 ESC/X 닫기 시 힙 누수/UAF, `stderr` 미수집, 편집 제한 문서 사전 차단 누락)
  - [ ] 개체 배치·저장·종료·복제 버그 수정 (`native_editor.cpp:180-198, 537, 644, 740-772, 1463, 1581-1623, 2214-2228`, `dx12_canvas.cpp:1148, 2655`, `main_window.cpp:253-262`, `pdf_tools_dialogs.h:429-436, 498-524`, `editor_pdf_ops.cpp:3033-3039`, `page_organizer_dialog.h:894-909` — `ArrangeObjects` 추가 개체 선택/속성 미동기화 및 비현재 페이지 클릭 불가, `saveAs()` 후 `opts.pdfPath` 미변경·`dirty=false`/복구 삭제, PDF/A·옵션 저장·구성기 다른 이름으로 저장 원본 덮어쓰기 미차단, `busy` 중 메뉴/새로고침 재진입, 다중 탭 종료 취소 시 앞 탭 복구 파일 선삭제, `duplicate_pages` 비정렬 `std::binary_search`, 구성기 미저장 닫기 확인 누락)
  - [ ] AcroForm 팝업·서명 창·HWPX 메모 목록 버그 수정 (`form_popup.cpp:36-41, 169-176, 216-279`, `editor_pdf_ops.cpp:1770`, `signature_dialog.cpp:544-550, 569-576, 592-600`, `hwpx_editor_dialog.cpp:302-396, 428` — `multiselect` 리스트박스 미구현, 편집 가능 콤보 포커스 아웃 유실, 여러 줄 `maxLen` 미검사, 동기 워커 중 팝업 지연, `ensureAcroFormCjkFont` 색상 연산자 손실; 서명 보관함 선택 후 새로 그리기/불러오기 시 이전 보관함 이미지 삽입; HWPX 메모 수정/삭제 후 선택 해제·버튼 무반응·배지 개수 미갱신·미저장 닫기 확인 누락)
- **리더 · 캔버스 · 회전 · 줌 · 북마크 · 메모리**
  - [ ] 키보드/스크롤/뷰포트 정합성 수정 (`main_window.cpp:895-929, 990-1017, 1833-1896`, `dx12_canvas.cpp:747-776, 941-961, 1068-1088, 1783-1791, 3209-3212` — `Esc` 메모/서명 배치 취소 불가, `PageUp/Down` `MainWindow` 가로채기, 연속 두 장 보기 우측 페이지(짝수)가 좌측 페이지로 스냅, `setZoom` 고정 `kPageGap` 스케일링으로 대용량 PDF 드리프트, 스크롤바 드래그 시 썸네일 뷰포트 미갱신, 프레젠테이션 중 `Ctrl+Tab` 시 크롬 영구 숨김, `Space` 팬 포커스 유실 시 영구 고정, 단면 모드 터치패드 누적 임계값 `120` 누락)
  - [ ] 회전·읽기 순서 복사·GPU 프리페치 버그 수정 (`reader_tab.cpp:333-361, 654-690`, `dx12_canvas.cpp:1105-1108, 1738-1752, 2125-2135, 2198, 3146-3148`, `mupdf_path.cpp:1402-1408` — 회전 시 미회전 썸네일 위 검색 박스 위치 불일치, 우클릭 회전 시 `syncSearchHitRotation` 누락, 스냅 가이드 전치, `Ctrl+Shift+C` 드래그 선택 사각 바운딩 박스 잘림, GPU 프리페치 최대 64배 전체 컴파일로 영구 CPU 폴백 유발 위험)
  - [ ] 북마크·HWPX 자동 새로고침·메모리 상한·상태 동기화 수정 (`reader_tab.cpp:1416, 1425, 1580-1589, 1620-1634, 2135, 2419-2446` — 계층 북마크 위/아래 이동 시 트리 손상, HWPX 자동 새로고침 시 활성 `preview.pdf` 선삭제 및 `QProcess` 누수, 썸네일 RAM 무제한 누적(48 MiB LRU 부재) 및 `annot_N.pdf` 구 리비전 미삭제, 리로드 시 검색 상태·탐색 기록 불일치, OCR 배너 조건 불일치, 읽기 전용/PDF-A에서 주석 관리 열람 차단, HWPX 세션/복원 보기 위치 누락)
- **셸 · 업데이터 · 설정 · i18n · IPC · 홈 · 워커 풀 · 내장 모드**
  - [ ] `ocr/leaflet-ocr.exe` 영어 번역(`.qm`) 로드 불가 수정 (`i18n.h:18-38` — `ocr/` 하위 경로 깊이 차이로 `leaflet_en.qm` 미탐색)
  - [ ] 언어·디스크 캐시 설정 불일치 수정 (`settings_store.cpp:342-354, 369-384`, `updater.cpp:148-167`, `main_window.cpp:1428-1444`, `app_dialogs.cpp:219-228, 347`, `home_page.cpp:651-731` — `uiLanguage()`가 `HKCU\Software\Leaflet`만 읽어 설치 프로그램 `sPDF\UILanguage`와 불일치, `resolveEffectiveUpdateLanguage()`가 `SPDF_UI_LANGUAGE` 무시 및 `--embedded`에서 `~/.spdf.json` 직접 접근, 보기 메뉴 디스크 캐시 `256 MB`/`512 MB`가 허용 목록에 없어 무시됨, 환경설정 `disk_cache_mb` 오표기 및 홈 미리보기 폴더 무제한 누적)
  - [ ] 업데이터 다중 창·취소 안전성 수정 (`main_window.cpp:248-316, 2316-2342` — 다른 Leaflet OS 프로세스가 열려 있어도 종료 시 무음 업데이트 실행, 대화형 업데이트 미저장 취소 시 인스톨러 선실행)
  - [ ] 단일 인스턴스 IPC·CLI·탭 분리 버그 수정 (`main.cpp:100-110, 133-136, 183-198`, `main_window.cpp:409-427, 2096-2128, 2598-2645` — CLI 다중 파일 첫 파일 외 드롭, 파일 없는 2차 실행 시 파이프 충돌, IPC `readyRead` 분할 패킷 파싱 실패, `--scan-pdf` `fromLocal8Bit` 깨짐, `startup_workspace=editor`에 리더 `AppUserModelID` 적용, 탭 재정렬 후 분리 시 엉뚱한 탭 분리 및 `closedTabs_` 오염)
  - [ ] 홈 화면 성능/갱신 및 `--embedded`/`--read-only` 정책 누수 수정 (`home_page.cpp:163, 585-589, 673, 683-691, 781-783, 894-898`, `main_window.cpp:949-958, 1225-1230, 1544-1563, 2810` — 홈 카드 `paint()` 프레임마다 `~/.spdf.json` 동기 파싱·`isEncrypted()` GUI 동기 오픈·편집 후 `previews_` 미무효화; 내장/읽기전용 모드에서 홈 `editorBtn_`·도구 메뉴 `compress/pdfToImages/imagesToPdf`·`recent/fav` 미비활성)
  - [ ] 워커 풀·`SceneService`·`QThreadPool` 생명주기 수정 (`reader_tab.cpp:172-180`, `raster_pool.cpp:104-108, 212-221`, `scene_service.cpp:61, 134, 391-405, 444-456, 587, 628` — `static QThreadPool`이 `QApplication` 종료 후 파괴, `setPowerSaver` 실행 중 워커 누락, `runRasterWorker` `LEAFLET_MUPDF_DIR` 무조건 덮어쓰기, `SceneService` 파이프 프레이밍 오류 영구 멈춤·취소 시 `%TEMP%` 누수·`parseResultBlob` 부호 협소화·stderr 미비움)

#### P2 — PyQt5 패리티 복구 및 UI 디테일

- [ ] **편집기 패리티 복구**: 아트보드 전체 보기(`artboards.py`), HWPX 도킹 실시간 미리보기 + 메모 위치 점프(`hwpx_tab.py`), 캔버스/도련(현재 페이지 크기·개별 도련)·제본 안내선 미리보기·숫자 자르기 미리보기/범위, 개체 8핸들·비율잠금·스타일·호버·`Shift+방향키`, 저장 옵션 정책 연동·PDF/A 폰트 임베딩, OCR 기울기 보정 역회전
- [ ] **리더 패리티 복구**: 썸네일 스크롤바 검색 적중 골드 틱(`SearchThumbnailScrollBar`), 캔버스 메모 호버 툴팁·클릭 열기·우클릭 메모 메뉴, 북마크 드래그 재배치·인라인 편집·현재 섹션 동기화, 두 장 보기 썸네일 2장 강조·회전 썸네일, 물리 DPI 100% 실제 크기, 비파괴 인메모리 검색 OCR, 미수정 PDF의 `다른 이름으로 저장...`, 주석 관리 HWPX 메모 지원
- [ ] **UI 디테일 정리**: 도움말 이중 퍼센트(`1%%`/`100%%`/`3200%%`, `app_dialogs.cpp:365, 405`), 환경설정 기본값 복원 `sidecarCheck` 누락, `CaptionButton` 복원 아이콘 호버 배경 불일치, `ResizeHandle` 상단 6px 버튼 가림, 중복 탭 대소문자 구분, 홈 다크모드 별 아이콘 대비·컨텍스트 열기 누락 파일 프롬프트 우회·로캘 `ko_KR` 정규화

#### 테스트 사각지대 보강

- [ ] **레거시 Python 테스트의 C++ 런타임 회귀 테스트 전환**: `test_update_service.py`, `test_background_update.py`, `test_settings.py`, `test_raster_pool.py`, `test_embedded_mode.py`가 실제 `updater.cpp`·`settings_store.cpp`·`home_page.cpp`·`window_chrome.cpp`·`SceneService`·`RasterWorkerPool` 동작을 검증하도록 보강하고, 소스 문자열 정규식 검사 의존도를 줄임
- [x] **네이티브 C ABI 전수 크래시 가드 및 MSVC ASan 검증 체계 구축** (`tests/test_native_crash_guard.py`, `tools/build/test_native_asan.bat` — 격리 서브프로세스 기반 전체 PDF export/스트레스 합성 PDF/실문서 코퍼스/`leaflet-qt.exe`·`leaflet-editor.exe` 실동작 검증 및 AddressSanitizer 실행 지원)
- [ ] **핵심 회귀 시나리오 추가**: 서명/도장 캔버스 배치, 미저장 주석 활성 중 구성기/OCR/양식 실행, 암호화 PDF 편집/도구/권한 차단, `RasterWorkerPool` 활성 작업 중 종료, 단일 인스턴스 다중 파일/분할 IPC/탭 분리, `leaflet-ocr.exe` 영어 i18n, 디스크 캐시 `256/512 MB` 왕복, `WM_DPICHANGED`, 내장 모드 홈/도구 메뉴 차단

### 우선 과제 — 실사용 핵심 리더·문서 기능

- [ ] **분할 보기 및 문서 비교 (Split View / Visual Diff)**
  - 같은 문서의 두 위치(본문 + 그림/참고문헌)를 한 창에서 보는 좌우/상하 분할 뷰와 두 PDF 버전의 동기 스크롤·시각적 차이 강조 오버레이를 제공합니다.
  - 검증: 고배율 확대·스크롤 동기화 응답성, GPU 메모리 상한 유지.
- [ ] **주석 고도화 및 주석 요약 내보내기**
  - 기존 형광펜·메모 외에 밑줄·취소선·도형(화살표/사각형)·자유 필기(Ink)를 추가하고, 주석 목록 사이드바 및 문서 전체 주석·발췌본 Markdown/텍스트 일괄 내보내기를 지원합니다.
  - 검증: PDF 표준 주석 외부 뷰어 상호 호환, 실행 취소/다시 실행 연동.
- [ ] **PDF 암호 설정/해제 및 제출 전 개인정보 정리(Sanitize)**
  - 열람·편집 암호 및 권한 플래그 설정/해제 GUI와 메타데이터·숨은 편집 데이터·주석 일괄 제거(임시 파일 원자적 저장 준수)를 제공합니다.
  - 검증: AES-256 암호 설정 후 자체 GPU 열람·외부 뷰어 호환, Sanitize 후 메타데이터 미잔존 확인.

### 리더·편집기·OCR 확장

- [ ] **EPUB 문서 직접 열기 및 리플로우 읽기**
  - 외부 변환기나 웹 엔진 없이 내장 MuPDF 리플로우 문서 경로(`fz_layout_document`)로 `.epub`(EPUB 2/3)을 직접 열어 기존 리더 UI에서 표시합니다.
  - 글꼴 크기·페이지 여백·표시 테마 변경 시 동적 재페이지네이션과 읽기 위치 유지를 지원하고, 목차·내부 링크·텍스트 선택·검색·북마크·최근 파일·세션 복원·인쇄/PDF 변환을 통합합니다.
  - 검증: 한글·영문·이미지 포함 EPUB 2/3 열기, 글꼴·창 크기 변경 시 재페이지네이션과 위치 유지, 목차 이동·검색·복사, 대용량 EPUB 메모리 상한 확인.
- [ ] **편집기 직접 조작 확장 (이미지 교체·크기 조절 · 영구 리댁션)**
  - 인라인 텍스트 편집과 사각형/이미지 추가·이동(`v1.43.0`)에 이어, 이미지 교체·크기 조절(8핸들)과 민감 정보의 텍스트 레이어·픽셀을 완전히 지우는 영구 먹칠 리댁션을 지원합니다.
  - 검증: 리댁션 후 텍스트 검색·복사 불가 확인, 실행 취소 및 안전 저장 호환.
- [ ] **OCR 실전 확장 (일괄 폴더 OCR · DirectML GPU 가속 선택)**
  - 여러 스캔 PDF의 검색 가능 PDF 일괄 변환과 기존 `onnxruntime.dll` 경로의 선택적 Windows DirectML 가속 옵션을 추가합니다(오프라인 CPU 기본 경로 및 경량화 유지).
  - 검증: CPU/DirectML 인식 결과 일치, 메모리 상한 및 취소 안전성.
- [ ] **HWPX 네이티브 GPU 직접 렌더링 및 `rhwp` 갱신** — 아래 [4절](#4-상세-계획--hwpx-네이티브-gpu-직접-렌더링) 참고
  - 임시 PDF 변환 경로를 제거(`rhwp` 라이브러리 직결)하고 최신 `rhwp`를 반영합니다.
- [ ] **PPT식 듀얼 모니터 발표자 모드**
  - 발표 화면과 발표자 화면을 별도 창으로 분리해 현재/다음 페이지 미리보기, 페이지 번호, 경과 시간, 모니터 선택·교체를 지원합니다(기존 `F5` 단일 화면 모드는 유지).
- [ ] **조판·레이아웃 편집 확장** — 아래 [5절](#5-상세-계획--조판레이아웃-편집-확장) 참고
  - mm 정밀 배치·여백/bleed/guide·SVG 배치, 연결 텍스트 프레임·스타일·마스터 페이지, ICC CMYK·PDF/X 내보내기, 모니터별 물리 PPI 보정(`Physical Size Calibration`, 후순위).

### 시스템·보안·유지보수 트랙

- [ ] **핵심 네이티브 의존성 보안·LTS 업그레이드**
  - Qt(`6.8.3` → `6.12 LTS`), MuPDF, ONNX Runtime, `rhwp`의 정기 보안·성능 업그레이드 및 ABI·패키징·용량 회귀 검증을 수행합니다.
- [ ] **레거시 Python/PyQt5 GUI 코드 단계적 은퇴**
  - 외부 내장 API(`pdfeditor.app`)와 빌드/CI 도구는 유지하되 미사용 `legacy_app.py` 및 `LEGACY_PYQT5` 테스트·구 GUI 모듈을 정리합니다.

## 4. 상세 계획 — HWPX 네이티브 GPU 직접 렌더링

목표는 HWPX 문서를 열 때 `rhwp.exe export-pdf`로 임시 PDF를 만들어 MuPDF로 다시 파싱하는 중간 단계를 없애고, MIT 라이선스 `rhwp`의 파서·조판 엔진 출력을 Leaflet의 DX12 GPU 장면(`LFSC v4`)으로 직접 변환하는 것입니다.

### 목표 경계 및 파이프라인

- **자체 조판 구현 배제**: 한글 렌더링 복잡도의 핵심은 XML 파싱이 아니라 조판(줄바꿈·금칙어·자간/장평·양쪽 정렬·다단·각주/미주·페이지 분할 표·어울림 배치·폰트 메트릭 보정)이므로, `rhwp`를 WASM/CLI(`wasm-api`)·Skia(`native-skia`)·PDF 역가져오기(`pdf-import`)를 제외한 순수 Rust 라이브러리(`default-features = false`)로 링크합니다.
- **프로세스 격리·메모리 상한**: 파싱과 조판은 GUI 프로세스 밖의 워커 프로세스에서 수행하고, 전체 페이지를 상주시키지 않고 현재 페이지와 인접 페이지만 제한된 캐시로 유지합니다.
- **목표 흐름**: `HWPX 파일` → 격리 워커(`rhwp::parser` + `DocumentCore` → 페이지별 조판·`paint` 명령 → `LFSC v4` 장면 + 텍스트/좌표 인덱스) → `spdf_d2d_renderer.dll` / DX12 SwapChain · CPU 폴백.

### 기능 동등성(Parity) 설계

- **메모 위치 탐색**: `dump-pages` / `dump-extents` stdout 파싱과 PDF 텍스트 검색 이원화를 없애고, `rhwp` 레이아웃 트리의 `(section, paragraph, row, col)` 주소에서 직접 페이지 번호와 사각형 좌표를 산출합니다.
- **텍스트 선택 · 복사 · `Ctrl+F` 검색**: 페이지별 글자/줄 단위 바운딩 박스와 읽기 순서를 리더의 선택·검색 모델 형식으로 내보내 기존 단축키와 하이라이트 UI를 유지합니다.
- **인쇄 · PDF 내보내기**: 열기 경로에서는 PDF를 생성하지 않고, **인쇄(`Ctrl+P`)**나 PDF 저장 시에만 온디맨드로 PDF 생성(또는 페이지 래스터)을 호출합니다.
- **썸네일 · 야간 LUT · 증분 갱신**: 페이지별 `LFSC v4` 축소 렌더 또는 워커 비트맵으로 썸네일을 공급하고, 저장 시 해당 리비전에 맞춰 장면을 갱신합니다.

### 단계별 실행 계획

| 단계 | 작업 내용 |
|---|---|
| **Phase 0** | 공식 풀 패키지 대신 `--no-default-features --features wasm-api` 슬림 `rhwp.exe` 빌드 유지 및 최신 `rhwp` 버전 반영(기존 `export-pdf`, `dump-pages --json`, `dump-extents` 계약 유지) |
| **Phase 1** | `rhwp::paint`(글리프 런/윤곽·도형·경로·이미지·SVG·클립·불투명도) → `LFSC v4` 1:1 직렬화 프로토타입 구현, 기존 PDF 경유 DX12 결과 대비 픽셀 차이·열기 시간·Peak RSS 측정 |
| **Phase 2** | 텍스트 좌표·단어 테이블·메모 앵커 직접 추출 및 리더 어댑터 연결 |
| **Phase 3** | 온디맨드 인쇄/PDF 내보내기 전환 및 열기 경로의 임시 PDF 생성·`dump-pages`/`dump-extents` 호출 제거 |

### 검증 기준 및 법적 고지

- **시각 정합성**: 표 분할·어울림 이미지·다단·수식/차트·한글 폰트 폴백 포함 대표 HWPX에서 기존 `export-pdf` + DX12 대비 글자 위치·줄바꿈·표 테두리 일치.
- **리소스·성능**: 첫 페이지 표시 지연, Peak RSS, 대용량 HWPX 페이지 이동 시 메모리 상한 기록.
- **법적 고지**: `rhwp`(MIT)와 내장 폰트 메트릭·글꼴 고지(`THIRD_PARTY_LICENSES.md`)를 기존 `tools/build/build_legal.py` 경로로 계속 포함.

## 5. 상세 계획 — 조판·레이아웃 편집 확장

기존 PDF 줄 단위 수정기를 넘어, A4 그림·제목·라벨 배치부터 다중 페이지 문자 조판·인쇄용 출력까지 Leaflet 편집 창(`EditorWindow` / 네이티브 편집 모델)에서 처리하기 위한 중장기 설계 요구사항입니다.

### 핵심 경계 및 화면 원칙

- **PDF 표시 장면과 편집 개체 모델 분리**: 기존 PDF 전체를 자동으로 분해해 그룹·문단·레이어까지 복원하거나 자동 리플로우하는 기능은 약속하지 않습니다. 새 조판 문서는 원본 PDF를 잠긴 배경 또는 배치 개체로 보존하고 새 개체부터 편집합니다.
- **통합 이력과 안전 저장**: 화면 픽셀과 분리된 정밀 PDF pt 좌표(표시만 mm/pt 반올림)를 사용하고, 드래그 중 임시 변환 → 확정 시 단일 명령(`Create`/`Delete`/`Transform`/`SetProperty`/`Group`)으로 기록합니다. 기존 PDF 연산과 조판 개체 명령은 하나의 통합 undo/redo 순서로 관리하며, 작업 파일(편집 구조·자산 보존)과 배포용 PDF 내보내기를 구분해 모두 임시 파일 원자적 교체를 적용합니다.
- **화면 구성 원칙**: 상단은 얇은 메뉴와 명령 모음(리더 복귀·열기·저장·실행 취소 고정, 메뉴 목표 순서: 파일 / 편집 / 개체 / 문자 / 선택 / 페이지 / 보기 / 창 / 도움말), 왼쪽은 얇은 도구 모음 및 페이지 썸네일·책갈피 패널, 중앙은 캔버스·핸들·눈금자/안내선, 오른쪽은 선택 대상에 따른 접이식 상황별 속성 패널과 개체 목록을 배치합니다.
- **조작 일관성**: 미구현 기능으로 긴 비활성 메뉴를 채우지 않고, 다중 선택 시 다른 값은 혼합 상태로 표시합니다. 입력란에서 Delete/문자 입력 중 한 글자 도구 단축키가 실행되지 않도록 하며, 기존 `Ctrl+E`·`Ctrl+B`·`Ctrl+Shift+P` 충돌표를 먼저 검증합니다. 편집기에 프레젠테이션·전체화면은 추가하지 않습니다.

### 단계별 실행 계획

| 단계 | 구현 묶음 | 핵심 요구사항 · 완료 조건 |
|---|---|---|
| **0. 기반 시제품** | 개체 ID·변환 행렬·통합 undo·최소 작업 파일 | 사각형 1개 생성 → 이동 → 취소 → 저장 → 재개방 → PDF 출력 일치 |
| **1. 실용 배치** | 새 배치 문서·빈 페이지, 도형·이미지·텍스트 프레임, 다중 선택, 속성 패널 | A4 한 장에 그림 6개와 제목·라벨을 배치하고 재편집 가능하게 저장 |
| **2. 정밀 작업** | mm 좌표·9점 기준점·비율 잠금, 정렬·분포(중심/빈 간격)·같은 크기, 그룹·잠금·숨김·겹침 순서, 눈금자·안내선·문서 격자·스냅, TrimBox/BleedBox/slug·재단선 모델, **PDF/SVG 직접 배치**·비파괴 자르기 | 회전·CropBox·고배율에서도 수치 입력·드래그·PDF 출력 좌표 일치. SVG는 [W3C SVG 2 secure static mode](https://www.w3.org/TR/SVG2/conform.html#secure-static-mode) 기준(스크립트·외부 참조·XXE 차단, 크기/중첩/시간 상한) 준수 |
| **3. 문자 조판** | 글꼴·크기·색상·정렬·줄간격·자간·커닝·문단 스타일·문자 스타일, **연결 텍스트 프레임**, 기준선 격자(baseline grid), 넘침 표시·누락 글꼴 점검 | 한글·영문 혼합 문서의 편집·저장·출력에서 줄바꿈과 원문 보존(넘침 시 자동 축소 금지) |
| **4. 반복 제작** | 개체 스타일(선·채움·프레임 재사용), 개체별 색조/채도/단색화 및 HEX 색상 코드 맞추기(PNG/SVG), 행·열 배열 복제, **마스터 페이지·템플릿**, 문서 전체 배치 규칙 검사·적용 | 공통 스타일 변경 영향과 페이지별 예외가 보존되고 한 번에 실행 취소 가능 |
| **5. 출력 강화** | ICC **CMYK·PDF/X** 내보내기, slug·재단표시 출력, 사전 점검, (후순위) 모니터별 물리 PPI 보정(**Physical Size Calibration**) | 대상 출력 조건을 독립 검증하고 실패 시 기존 결과물 보존. 글자 윤곽선 변환은 원문 보존 출력 옵션부터 제공 |

### 명시적 제외 범위

- Illustrator 전체 기능 복제 및 임의 `.ai` 파일 원본 편집 구조 복원
- 모든 PDF 기존 요소의 자동 완전 편집 개체 변환
- 베지어 점 편집, 패스 합치기·빼기, 메시·블렌드·왜곡·원근·라이브 페인트·복잡한 필터
- PPTX 직접 편집·왕복 저장, EPS 직접 가져오기·출력(PDF·이미지·SVG 사용)
- 수식 엔진, 세로쓰기, 긴 책의 자동 페이지 생성·목차·색인, 별색/분판 등 전체 인쇄 공정 완전 지원
- 생성형 도구·이미지 추적, 외부 폰트 서비스 필수 의존, 내장 모드 정책 변경

### 성능·품질 검증 기준

- **지연·메모리**: 첫 화면, 캐시 재사용, 입력 후 첫 반응, 드래그 프레임 p50/p95, 확정 후 정밀 화면, 저장 시간을 분리 측정합니다. `1 / 100 / 1,000`개 자체 생성 개체와 고해상도 이미지 조합에서 화면 밖 제외·자원 재사용·메모리 상한을 점검합니다.
- **GPU/CPU·좌표 정합성**: GPU와 CPU 경로에서 동일 모델 좌표·선택 영역·클리핑·자르기를 비교하고, 회전·CropBox·고배율(최대 800%)에서도 화면과 PDF 출력이 일치해야 합니다.
- **안전성**: 이동 1회는 undo 1회, `Esc` 취소는 이력 추가 없음, 그룹 변형·페이지 재정렬 후 ID와 선택 복원, 외부 수정 PDF에 구 모델 덧씌우기 방지, 암호·편집 제한 플래그 준수, 한국어·영어 및 Windows `100/125/150/200%` 배율 검증.

## 6. 관련 문서

- 현재 기능 안내: [README.md](../../README.md)
- 아키텍처·성능: [아키텍처 개요](../architecture/README.md) · [프로세스 격리](../architecture/PROCESS_ISOLATION.md) · [Windows 렌더링 백엔드](../architecture/WINDOWS_RENDERING_BACKEND.md)
