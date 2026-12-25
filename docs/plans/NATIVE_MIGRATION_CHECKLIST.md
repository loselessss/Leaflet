# Leaflet 네이티브 C++/Qt 6 전환 체크리스트

최종 갱신: 2026-12-25 · 대상 버전: `1.42.0`

이 문서는 남아 있는 Python/PyInstaller 워커(`leaflet-editor.exe`, `leaflet-ocr.exe`)를 네이티브 C++/Qt 6로 단계별 전환해 PyInstaller 의존성을 제거하기 위한 작업 체크리스트입니다.

## 예상 효과

- 현재 배포본(`dist/`): `Leaflet` 251.4 MiB + `Leaflet-ocr` 212.9 MiB = **464.3 MiB** (MSIX 148.7 MiB)
- 제거 대상: `cv2.pyd` (81.87 MiB), `libscipy_openblas64` (19.64 MiB), Python 런타임(`python314.dll`/stdlib), `numpy`, `Pillow`, `rapidocr`, `pyclipper`/`shapely`, PyInstaller 부트로더 및 중복 DLL
- 전환 후 `Leaflet-ocr`: 네이티브 `leaflet-ocr.exe` + `onnxruntime.dll` (16.52 MiB) + `.onnx` 모델 3개 (22.89 MiB) → **~40 MiB** (약 80% 감소)
- 워커 기동 시간: Python 부팅(~0.5–1.5초) → 네이티브 즉시 기동(~15–30ms)

---

## 0단계: 이미 C++/Qt 6·Rust로 완료된 영역

- [x] 리더 셸·탭·홈·상태 표시줄·전원 관리 (`native/qt_shell/src/main_window.cpp`, `home_page.cpp`)
- [x] GPU/CPU 렌더링 파이프라인 (`dx12_canvas.cpp`, `scene_service.cpp`, `raster_pool.cpp`, `native/path_packer`, `native/dx12_experiment`, `native/d2d_renderer`)
- [x] 편집기·페이지 구성기·PDF 도구·주석 관리 UI (`native_editor.h`, `page_organizer_dialog.h`, `pdf_tools_dialogs.h`, `annotation_dialog.h`)
- [x] 2단 읽기 순서 복사 (`Ctrl+Shift+C`, `pdf_bridge.h` → `leaflet_mupdf_path.dll`)
- [x] 암호화 PDF GPU 직접 렌더링 + AES-256-GCM 암호화 SQLite 디스크 캐시 (로컬 구현 완료)

---

## 1단계: 편집기 백엔드 워커 네이티브 전환 (`leaflet-editor.exe` — 완료, ~180 KB)

대상: `pdfeditor/native_editor_worker.py` + `core.py` + `compression_core.py` + `conversions.py` + `binding_guides.py` + `save_options_core.py` + `page_ranges.py`

구현 위치: `native/qt_shell/src/editor_worker/` (`mupdfcpp64.dll` 지연 로드 + `Qt6::Core`/`Qt6::Gui`, 바이너리 크기 `179.5 KB`)

- [x] **프로세스·안전 저장 기반**
  - [x] 이진 모드 UTF-8 stdin/stdout JSON 프로토콜
  - [x] `mupdfcpp64.dll` 지연 로드(`/DELAYLOAD:mupdfcpp64.dll`) 및 경로 탐색
  - [x] 암호화 PDF·편집 제한(`PDF_PERM_MODIFY`) 차단
  - [x] 임시 파일 저장 후 핸들 해제 및 원자적 교체(`MoveFileExW`)
  - [x] `in_place`와 `rasterize_dpi` 동시 사용 차단, 원본과 동일한 `output` 경로 차단
- [x] **북마크 연산 (5종)**
  - [x] `bookmark`, `rename_bookmark`, `delete_bookmark`, `reorder_bookmarks`(양쪽 포맷), `replace_bookmarks` (UTF-16BE 한글 지원)
- [x] **페이지 연산 (8종)**
  - [x] `reorder_pages`, `delete_pages`, `rotate_pages`, `insert_blank`, `rotate`, `move`, `delete`, `insert`(외부 PDF 병합 삽입)
- [x] **판형·여백·안내선 (4종)**
  - [x] `crop_pages`/`crop`, `canvas_size`, `bleed`(콘텐츠 스트림 이동 + Trim/BleedBox), `binding_guides`(6방향·점선·홀짝 대칭)
- [x] **주석 연산 (4종)**
  - [x] `highlight`, `note`, `edit_note`, `delete_annot`
- [x] **텍스트·워터마크·OCR 레이어 (5종)**
  - [x] `text`, `replace`(리댁션 + 폭 맞춤 축소), `watermark`/`watermark_pages`(회전·투명도 ExtGState), `ocr`(투명 텍스트 `3 Tr` + 가로 스케일 보정 + CJK 폰트), `inspect_spans`/`spans`
- [x] **PDF 도구 (6종)**
  - [x] `compress`(`lossless`/`balanced`/`strong` + `pdf_rewrite_images`), `merge`, `split`(범위 파서), `extract`, `pdf_to_images`(PNG/JPEG), `images_to_pdf`(PNG/JPG/BMP/TIFF)
- [x] **옵션 저장**
  - [x] `remove_metadata`, `remove_editing_data`(`SPDFObjects`), `illustrator_compatible`(`PieceInfo/Illustrator` 분리), `rasterize_dpi`(이미지 PDF 저장)
- [x] **빌드·배포·검증**
  - [x] `native/qt_shell/CMakeLists.txt` 및 `native/build_qt_shell.bat`에 `leaflet-editor` 타깃 및 배포 추가
  - [x] `tests/test_native_editor_cpp.py` 전 항목 통과 및 기존 회귀 테스트 확인

---

## 2단계: OCR 백엔드 워커 네이티브 전환 (`leaflet-ocr.exe` — 완료, ~120 KB)

대상: `pdfeditor/ocr_subprocess.py` + `ocr_page_source.py` (`cv2`, `numpy`, `rapidocr`, `pyclipper`, `shapely` 제거)

구현 위치: `native/qt_shell/src/ocr_worker/` (ONNX Runtime C API v20 동적 로드 + `mupdfcpp64.dll` 지연 로드, 실행 파일 `0.12 MiB`, `ocr/` 전체 `70.50 MiB` — 부모 `mupdfcpp64.dll`/`Qt6Core.dll` 공유 시 순수 추가 **~39.6 MiB**)

- [x] `mupdfcpp64.dll` 직접 페이지 렌더 (긴 변 5100px, 1–6배율, 암호화 PDF 인증 및 `pooled_raster` 모드 지원)
- [x] C++ 이미지 전처리: Otsu 이진화, deskew(0.3°–5.0°), 저대비 보정(CLAHE), 언샤프 마스크
- [x] 2단 거터 감지 및 세로 타일 분할·IoU 중복 병합
- [x] ONNX Runtime C API(`onnxruntime.dll`) 추론 파이프라인:
  - [x] Det: `PP-OCRv6_det_small.onnx` + DBNet 후처리(컨투어·사각형 unclip 확장·원근 crop)
  - [x] Cls: `ch_ppocr_mobile_v2.0_cls_mobile.onnx` (180° 방향 보정)
  - [x] Rec: `korean_PP-OCRv5_rec_mobile.onnx` (모델 내장 `character` 메타데이터 + CTC 디코딩)
- [x] 기존 JSON 줄 단위 스트리밍 프로토콜(`page`/`progress`/`error`/`done`) 호환 및 회귀 테스트 (`tests/test_native_ocr_cpp.py`)
- [x] `PaddleOCR-VL` 내장 UI·워커에서 제거 (오프라인 기본 ONNX C++ 엔진 단일화)

---

## 3단계: PyInstaller 완전 제거 및 네이티브 패키징·CI 전환 (완료)

실측 결과: 기존 `dist/Leaflet` **251.4 MiB** + `dist/Leaflet-ocr` **212.9 MiB** = **464.3 MiB** → 순수 네이티브 `dist/Leaflet` **134.76 MiB** (**-329.5 MiB, 71% 감소**; `ocr/` **46.14 MiB**, `mupdfcpp64.dll` **25.07 MiB** 단일 공유)

- [x] `packaging/spdf.spec` 제거 → 순수 네이티브 스테이징 스크립트(`tools/build/stage_release.py`)로 전환
- [x] `tools/build/build_exe.bat`, `tools/build/verify_qt_package.py`(PyInstaller `CArchiveReader` 검사 제거 및 Python/cv2/PyQt5/중복 `ocr/mupdfcpp64.dll` 차단), `packaging/installer.iss`, `tools/build/build_msix.py` 정리
- [x] `leaflet-editor.exe`·`leaflet-ocr.exe` 버전·아이콘 리소스(`.rc`) 추가 및 `mupdfcpp64.dll` 부모 폴더 공유
- [x] `requirements-build.txt`, `.github/workflows/release.yml`, `.github/workflows/msix.yml`에서 PyInstaller·`opencv-python-headless`·`rapidocr` 의존성 제거
- [x] 패키징·MSIX·라이선스 테스트(`test_build_payload`, `test_release_packaging`, `test_msix`, `test_licensing`) 갱신
- [x] 편집기 캔버스 직접 클릭 텍스트 수정·클릭 텍스트 추가·드래그 여백 자르기(실시간 어둡기 마스크)·스캔본 배경 정리(`is_scanned` 자동 감지 및 주변 배경/전경색 샘플링)
