# Leaflet 아키텍처

2026-12-24 · 1.41.7 배포본 기준 (1.41.8 개발 중)

## 문서를 열고 화면에 표시하기

![Leaflet 멀티 프로세스 및 하이브리드 GPU/CPU 렌더링 아키텍처](render-flow.svg)

| 단계 | 담당 | 동작 |
|---|---|---|
| 창과 입력 | C++ Qt 6 셸 (`leaflet-qt.exe`, `Dx12Canvas`) | 탭, 단일 인스턴스(`QLocalServer`), 세션·읽기 위치 복원, 주석·책갈피, 프레젠테이션, 오버프린트 인쇄 미리보기를 담당한다. 배포본에는 PyQt5를 포함하지 않는다. |
| 장면 준비 | `SceneService`, 독립 Rust CPU 장면 컴파일 워커 | CPU에서 `leaflet-gpu-scene-worker.exe`(`--transfer-workers 2`)와 `leaflet_mupdf_path.dll`로 GPU용 장면을 컴파일하고, SQLite 디스크 캐시(`v2\|...\|pageIndex\|...`)와 고배율(>1.5×) 뷰포트 크롭 장면을 관리한다. |
| 화면 제출 | DX12, Direct2D 또는 CPU | 지원 환경에서는 DX12(`leaflet_dx12_experiment.dll`)로 타일을 렌더링·합성하고, Direct2D(`spdf_d2d_renderer.dll`) 전용 GPU 경로와 CPU 래스터 폴백(`RasterWorkerPool`)도 제공한다. |
| CPU 래스터 · 썸네일 | 상주 `--raster-worker` 멀티 프로세스 풀 | 익명 메모리 파이프(`LRW1`)로 통신하며 단일 페이지 4밴드 가로 분할 병렬 렌더링, 암호화 PDF 메모리 전용 암호 전달, 홈 미리보기 디스크 캐시를 수행한다. |
| 보조 프로세스 | 편집기, OCR, 한글 변환기, 검사기 | 편집기(`leaflet-editor.exe`), 오프라인 OCR 워커(`leaflet-ocr.exe`), `.hwp`/`.hwpx` 변환기(`rhwp.exe`), 개발용 함수 검사기(`--profile-inspector`)를 별도 프로세스로 격리한다. |

**진단 시** 장면 컴파일, 타일 그리기, 화면 합성, 프레임 제출을 구분한다. 첫 화면에는 미리보기가 포함될 수 있다. 여러 워커의 누적 시간을 합하면 사용자가 기다린 시간보다 길어질 수 있다. [측정 결과와 조건](../benchmarks/README.md)

## 1.41.4~1.41.6 주요 아키텍처 전환

- **독립 Qt 6 셸과 PyQt5 제거** — 배포용 데스크톱 앱을 `leaflet-qt.exe` 기반으로 전환하고 배포본에서 PyQt5와 미사용 런타임(`dxcompiler.dll`, `dxil.dll`, 미사용 레이아웃 ONNX, 중복 `_path_packer` 및 편집기 측 `numpy`)을 제거해 설치 파일 용량을 107.34 MiB(`v1.41.6`)로 줄였다.
- **아웃오브프로세스 내장 API** — `pdfeditor.app.new_window()` / `AppWindow`는 호스트 프로세스에 GUI 바인딩을 임포트하지 않고 `leaflet-qt.exe`를 `--embedded` / `--read-only` 인자로 별도 프로세스 실행한다.
- **멀티 프로세스 CPU 래스터 풀 및 한글 문서 지원** — `--raster-worker` 풀(4밴드 병렬 분할, 1페이지 썸네일 재사용, 암호화 PDF 익명 파이프 인증)을 복원하고 내장 `rhwp.exe` 엔진으로 `.hwp`/`.hwpx` 읽기 전용 열람·검색·인쇄·PDF 내보내기·변경 자동 새로고침을 통합했다.
- **세션 복원 · 업데이트 분리 · 번역** — 일반 종료 시 탭·창 크기·보기 상태를 자동 저장/복원하고 닫은 탭 다시 열기(`Ctrl+Shift+T`)를 지원한다. GitHub판은 24시간 간격 자동 확인과 **도움말 → 업데이트 확인...**을 제공하며(내장 모드 및 MSIX Store판 제외), 영어 UI는 `pdfeditor/catalogs/leaflet_en.qm`을 `QTranslator`로 로드한다.

## 상세 문서

[리더 API](READER_INTEGRATION.md) · [프로세스 격리](PROCESS_ISOLATION.md) · [Rust 장면 컴파일러](RUST_SCENE_COMPILER_REWRITE.md) · [Windows 렌더러](WINDOWS_RENDERING_BACKEND.md) · [백그라운드 장면 준비](BACKGROUND_SCENE_PREFETCH.md) · [설계 이력](../plans/PLAN.md)
