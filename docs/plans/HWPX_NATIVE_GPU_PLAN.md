# HWPX 네이티브 GPU 직접 렌더링 전환 계획

시작: 2026-12-16 · 기준: Leaflet 1.41.4 · 참조 엔진: `rhwp` v0.9.1

목표는 HWPX 문서를 열 때 `rhwp.exe export-pdf`로 임시 PDF를 만들어 MuPDF로 다시 파싱하는 중간 단계를 없애고, `rhwp`의 파서·조판(레이아웃 엔진) 출력을 Leaflet의 DX12 GPU 장면(`LFSC v4`)으로 직접 변환하는 것이다.

---

## 1. 배경 및 경계 선택

- **현재 구조 (`pdfeditor/hwpx_tab.py`, `pdfeditor/hwpx.py`)**:
  - `HwpxDocument`가 HWPX ZIP/XML에서 본문 run과 메모를 직접 파싱·편집한다.
  - 화면 표시를 위해 `rhwp.exe export-pdf`를 별도 프로세스로 실행해 임시 PDF를 생성한 뒤, 읽기 전용 `Document`(MuPDF)로 열어 기존 PDF 리더 파이프라인(렌더링·검색·텍스트 선택·인쇄·썸네일)을 재사용한다.
  - 메모 위치가 본문 텍스트만으로 특정되지 않는 경우 `rhwp.exe dump-pages --json`과 `dump-extents`를 추가 실행해 좌표를 보정한다.
- **"파서만 남기고 조판 자체 구현"을 배제하는 이유**:
  - 한글(HWP/HWPX) 렌더링 비용과 복잡도의 핵심은 XML 파싱이 아니라 조판(한글 줄바꿈·금칙어·자간/장평·양쪽 정렬·다단·각주/미주·페이지 분할 표·어울림 배치·폰트 메트릭 보정)이다.
  - 조판 엔진을 새로 구현하는 대신, MIT 라이선스의 `rhwp` 라이브러리 크레이트(`rhwp::parser`, `rhwp::document_core::DocumentCore`, `rhwp::renderer`/`rhwp::paint`)를 그대로 사용해 레이아웃 결과를 직접 받아 처리한다.

---

## 2. 목표 아키텍처 (Target Pipeline)

```
HWPX 파일
  └─▶ 별도 워커 프로세스 (GUI 프로세스와 분리)
        ├─ rhwp::parser + DocumentCore (default-features = false)
        ├─ 페이지별 조판 트리 및 paint 명령 생성
        └─ LFSC v4 GPU 장면 직접 방출 (+ 선택·검색·메모용 텍스트/좌표 인덱스)
              └─▶ spdf_d2d_renderer.dll / DX12 SwapChain · CPU 폴백
```

1. **의존 경계**:
   - `rhwp`를 WASM/CLI(`wasm-api`), Skia(`native-skia`), PDF 역가져오기(`pdf-import`)를 제외한 순수 Rust 라이브러리(`default-features = false`)로 링크한다.
   - 기존 `native/path_packer`의 `LFSC v4` 직렬화 포맷과 `native/bin/spdf_d2d_renderer.dll` (DX12 컴퓨트 + SwapChain 합성기)를 그대로 재사용한다.
2. **프로세스 격리 및 메모리 상한 (`AGENTS.md` 준수)**:
   - 파싱과 조판은 GUI 프로세스 밖의 워커 프로세스에서 실행해 크래시·메모리 급증으로부터 편집기 창을 보호한다.
   - 전체 페이지 장면을 한꺼번에 상주시키지 않고 현재 페이지와 인접 페이지만 제한된 캐시로 유지한다.

---

## 3. 기능 동등성(Parity) 설계

PDF 경유를 제거하면 `Document`가 무료로 제공하던 부가 기능을 HWPX 레이아웃 어댑터로 대체해야 한다.

- **메모 위치 탐색 (`pdfeditor/hwpx_memo_location.py`)**:
  - `dump-pages`/`dump-extents` stdout 텍스트 파싱과 PDF 텍스트 검색 이원화를 없애고, `rhwp` 레이아웃 트리의 `(section, paragraph, row, col)` 주소에서 직접 페이지 번호와 사각형 좌표를 산출한다.
- **텍스트 선택 · 복사 · `Ctrl+F` 검색**:
  - 페이지별 글자/줄 단위 바운딩 박스와 읽기 순서를 리더의 선택·검색 모델 형식으로 내보내 기존 단축키와 하이라이트 UI를 그대로 유지한다.
- **인쇄 · PDF 내보내기**:
  - 문서를 여는 경로에서는 PDF를 만들지 않는다. 사용자가 **인쇄(`Ctrl+P`)**나 PDF 저장을 실행할 때만 온디맨드로 `pdf-writer` 기반 PDF 생성(또는 페이지 래스터)을 호출한다.
- **썸네일 · 야간 LUT · 편집 후 증분 갱신**:
  - 사이드바 썸네일은 페이지별 `LFSC v4` 축소 렌더 또는 워커 비트맵으로 공급하며, `HwpxTab` 본문/메모 저장 시 해당 문서 리비전에 맞춰 장면을 갱신한다.

---

## 4. 단계별 실행 계획

- **Phase 0 — 설치 용량 우선 절감 (현재 적용 대상)**:
  - 공식 풀 패키지 `rhwp.exe`(약 74.2 MB, `native-skia`/`embed-icudtl`/`pdf-import` 포함) 대신, `rhwp v0.9.1` 소스에서 `--no-default-features --features wasm-api`로 슬림 `rhwp.exe`를 빌드해 교체한다.
  - Leaflet의 기존 `export-pdf`, `dump-pages --json`, `dump-extents` 계약과 MIT/서드파티 라이선스 고지를 그대로 유지한 채 번들/설치본 크기를 즉시 줄인다.
- **Phase 1 — `rhwp::paint` → `LFSC v4` 직렬화 프로토타입**:
  - `rhwp`의 그리기 명령(글리프 아웃라인/런, 직사각형·선·경로, 이미지, SVG, 클립, 불투명도)과 `LFSC v4` 명령 간 1:1 매핑기를 구현한다.
  - 대표 HWPX 문서로 기존 PDF 경유 DX12 결과 대비 픽셀 차이·열기 시간·Peak RSS를 측정한다.
- **Phase 2 — 선택·검색·메모 직접 좌표 연동**:
  - 텍스트 좌표·단어 테이블 및 메모 앵커 직접 추출을 구현하고 `HwpxTab`의 뷰어 어댑터로 연결한다.
- **Phase 3 — 온디맨드 인쇄/내보내기 및 임시 PDF 경로 제거**:
  - 열기 경로의 임시 PDF 생성과 `dump-pages`/`dump-extents` 서브프로세스 호출을 완전히 제거한다.

---

## 5. 검증 기준 및 유의 사항

- **시각 정합성**: 대표 HWPX 문서(표 분할, 어울림 이미지, 다단, 수식/차트, 한글 폰트 폴백 포함)에서 기존 `export-pdf` + DX12 경로 대비 글자 위치·줄바꿈·표 테두리가 유지되어야 한다.
- **리소스·성능**: 첫 페이지 표시 지연, Peak RSS, 대용량 HWPX 페이지 이동 시 메모리 상한을 기록한다.
- **법적 고지**: `rhwp`(MIT)와 내장 폰트 메트릭·글꼴 고지(`THIRD_PARTY_LICENSES.md`)를 기존 `tools/build/build_legal.py` 경로로 계속 포함한다.
