# Leaflet 설계 계획 및 로드맵

최종 정리: 2026-12-25 · 기준 버전: `1.42.0` (개발 중: `1.42.1`)

이 문서는 Leaflet의 **불변 설계 원칙**, **버전별 주요 마일스톤 완료 이력**, **향후 개발 로드맵**을 관리합니다.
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
| `v1.42.0` | 암호화 PDF GPU 직접 렌더링 및 Windows CNG `AES-256-GCM` 암호화 디스크 캐시, 독립 네이티브 편집/도구 워커(`leaflet-editor.exe`, `--daemon`) 및 오프라인 OCR 워커(`leaflet-ocr.exe`) 전환, PyInstaller 제거 및 배포본 약 71% 경량화(`464 MiB → 135 MiB`), 리더 기반 Fluent 편집기(`EditorWindow`)·직접 캔버스 편집·스캔 배경 정리·Fluent OCR 미리보기 작업 공간(장별 밝기/대비 보정), 한국어 Windows MSVC/Ninja 증분 빌드 수정 |

## 3. 향후 개발 로드맵 (미완료 과제)

- [x] **암호화 PDF GPU 직접 렌더링**
  - 익명 메모리 파이프(`--pipe-service`) 기반 암호 인증·장면 전송으로 `%TEMP%` 평문 임시 파일과 홈 미리보기 PNG 디스크 캐시 기록을 차단했습니다.
  - 열람 암호가 설정된 PDF는 Windows CNG(`PBKDF2-HMAC-SHA256` + `AES-256-GCM`, 랜덤 salt/nonce, `LFEC` 헤더)로 SQLite 장면 디스크 캐시를 암호화해 재열람 속도를 유지하고, 소유자 암호만 걸린 문서는 디스크 캐시를 건너뜁니다.
  - 검증: AES-256 암호화 PDF GPU 열기·확대·이동, `%TEMP%` 평문/암호 미기록, SQLite 캐시 암호문 저장·복호화·위변조/오암호 거부, 잘못된 암호 및 편집 제한 플래그 처리 유지.
- [ ] **EPUB 문서 직접 열기 및 리플로우 읽기**
  - 외부 변환기나 웹 엔진 없이 내장 MuPDF 리플로우 문서 경로(`fz_layout_document`)로 `.epub`(EPUB 2/3)을 직접 열어 기존 리더 UI에서 표시합니다.
  - 글꼴 크기·페이지 여백·표시 테마 변경 시 동적 재페이지네이션과 읽기 위치 유지를 지원하고, 목차·내부 링크·텍스트 선택·검색·북마크·최근 파일·세션 복원·인쇄/PDF 변환을 통합합니다.
  - 검증: 한글·영문·이미지 포함 EPUB 2/3 열기, 글꼴·창 크기 변경 시 재페이지네이션과 위치 유지, 목차 이동·검색·복사, 대용량 EPUB 메모리 상한 확인.
- [x] **한국어 Windows MSVC 증분 빌드 헤더 의존성 추적 개선 (`native/build_qt_shell.bat`)**
  - 이중 인코딩 깨짐으로 기록되던 `rules.ninja`의 `msvc_deps_prefix`를 `cl.exe /showIncludes` 원시 바이트 기준으로 자동 보정(`tools/build/fix_ninja_deps_prefix.py`)해 증분 헤더 추적과 빌드 출력 노이즈를 함께 해결했습니다.
  - 또한 Windows DX12/D2D 빌드에서 불필요한 `WrapVulkanHeaders` 탐색 경고를 비활성화했습니다.
- [ ] **조판·레이아웃 편집 확장** — [LAYOUT_EDITING_PLAN.md](LAYOUT_EDITING_PLAN.md)
  - mm 정밀 배치·여백/bleed/guide·SVG 배치, 연결 텍스트 프레임·스타일·마스터 페이지, ICC CMYK·PDF/X 내보내기, 모니터별 물리 PPI 보정(`Physical Size Calibration`, 후순위).
- [ ] **PPT식 듀얼 모니터 발표자 모드**
  - 발표 화면과 발표자 화면을 별도 창으로 분리해 현재/다음 페이지 미리보기, 페이지 번호, 경과 시간, 모니터 선택·교체를 지원합니다(기존 `F5` 단일 화면 모드는 유지).

## 4. 관련 문서

- 현재 기능 안내: [README.md](../../README.md)
- 세부 계획: [LAYOUT_EDITING_PLAN.md](LAYOUT_EDITING_PLAN.md) · [EDITOR_UPDATE_PLAN.md](EDITOR_UPDATE_PLAN.md)
- 아키텍처·성능: [아키텍처 개요](../architecture/README.md) · [프로세스 격리](../architecture/PROCESS_ISOLATION.md) · [Windows 렌더링 백엔드](../architecture/WINDOWS_RENDERING_BACKEND.md)
