# 개발 실행 환경

C++ Qt 6 데스크톱 셸(`native/bin/qt_shell/leaflet-qt.exe`), Rust GPU 장면 컴파일러,
MuPDF 브리지, DX12/Direct2D 렌더러, Python 편집·OCR 워커, `rhwp.exe`(HWP/HWPX)로 구성되어 있습니다.

`run.py`, `run.pyw`, `run_profile.pyw`는 `pdfeditor/dev_startup.py`를 통해 저장소의 `.venv`가
있으면 먼저 해당 Python을 선택한 뒤, 빌드된 `leaflet-qt.exe`를 QA 버전 표시(`[QA VERSION]`)와
함께 실행합니다. 설치본과 다른 프로그램의 내부 모듈 실행에는 이 개발 런처 전환이 적용되지 않습니다.
개발·QA 실행(`LEAFLET_QA_VERSION` 설정 시)에서는 세션 내 RAM 캐시는 유지하면서 GPU 장면 SQLite 디스크 캐시, 홈 미리보기 디스크 캐시, DirectStorage 스크래치 캐시를 건너뜁니다.

`run.py`는 콘솔과 함께, `run.pyw`는 콘솔 없이 개발본을 엽니다.
함수 검사기를 함께 열려면 `python run.py --profile` 또는 `python run_profile.pyw`를 사용합니다(`--profile-inspector` 별도 프로세스). 마지막 창을 닫으면 종료합니다.

데스크톱 셸을 수정한 뒤에는 `native\build_qt_shell.bat`로 `native/bin/qt_shell/leaflet-qt.exe`를
다시 빌드·배포합니다. Rust 확장과 GPU 장면 워커는 `python native/build_path_packer.py`,
MuPDF 브리지는 `python native/build_mupdf_path.py`로 빌드합니다.

진단용 환경 변수:

- `LEAFLET_RENDER_BACKEND` (`auto`, `gpu`, `cpu`): 해당 실행의 화면 렌더러 강제 지정.
- `LEAFLET_CPU_WORKERS` (`1`~`8`): `--raster-worker` 프로세스 풀 크기 지정(기본값 `clamp(cores / 2, 2, 4)`).
- `LEAFLET_SCENE_PREFETCH=0`: 페이지 이동 지연 진단 시 주변 페이지 백그라운드 준비 비활성화.

[소스·빌드 안내](../../SOURCE_CODE.md),
[리더 API 연동](../architecture/READER_INTEGRATION.md),
[Windows 렌더러](../architecture/WINDOWS_RENDERING_BACKEND.md),
[MSIX 패키징](MSIX.md)을 참고하세요.
