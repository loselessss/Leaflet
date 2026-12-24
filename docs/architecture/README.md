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

## GPU 장면 컴파일러 구조 및 벤치마킹 기준

### 확정된 구조 요약

- **읽기 전용 장면과 실행 자원 분리** — `ReplayIndex`(SoA 컬링·스코프 인덱스)와 `SceneData`를 불변 공유 게시하고, 컨텍스트별 실행 자원은 `SceneBinding`으로 분리해 GPU 작업 스레드에서 선택 준비한다.
- **타일별 실행 계획과 임시 표면 관리** — PDF 표시 순서·마스크·backdrop·COPY/knockout/비격리 장벽을 보존하면서 교차 명령만 선택 실행하고, 타일 임시 표면은 256슬롯 D3D11 texture-array로 공유 예산 안에서 관리한다.
- **고배율 영역·소스 컴파일 최적화** — 고배율 뷰포트 영역 이미지 분리, 보간이 같은 단일 이미지 마스크의 알파 결합, 작은 isolated knockout 복합 삽화의 선택적 투명 이미지 컴파일을 적용한다.

### 단계별 벤치마킹 · 채택 기준

- 동일 시료(ACB 2019·2015 포스터 등), `1200×900` viewport, 맞춤·100%·200% 조건에서 매 표본마다 새 장면을 생성해 결과 캐시 효과와 분리해 측정한다(문서와 결과물은 소스에 포함하지 않음).
- 초기 장면 생성, 작업 제출, 첫 타일, 전체 정밀 완료, GPU 진단 readback을 구분하고 중앙값과 P95를 함께 기록한다(측정 중 다른 GPU 검사·빌드 금지).
- 기준 버전 대비 BGRA 픽셀 일치를 확인하고, 의도한 반올림 변경이나 근사는 별도 비교와 허용 오차로 기록한다.
- 배열·버퍼 용량 감소와 실제 RSS·commit·VRAM 실측을 구분하며, 컨텍스트별 자원 복사와 공유 객체의 추가 비용까지 포함해 판단한다.
- 작업 교체, 원본 해제, DPI 변경, 취소 안전성을 함께 검증하고 공개 ABI와 CPU 폴백 경로를 유지한다.

## 상세 문서

[리더 API](READER_INTEGRATION.md) · [프로세스 격리](PROCESS_ISOLATION.md) · [Rust 장면 컴파일러](RUST_SCENE_COMPILER_REWRITE.md) · [Windows 렌더러](WINDOWS_RENDERING_BACKEND.md) · [백그라운드 장면 준비](BACKGROUND_SCENE_PREFETCH.md) · [설계 이력](../plans/PLAN.md)
