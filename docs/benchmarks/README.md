# sPDF → Leaflet 성능 변화 · 1.29.3~1.41.3

**초기 Complex PDF의 장면 제출 시간은 211.05 → 210.29 → 47.67ms로 77.4% 줄었다.** 네이티브 장면 재사용만으로는 0.4% 줄었고, 마스크 합성 범위를 실제 표시 영역으로 좁히면서 대부분의 개선이 나왔다.

![버전별 렌더링 최적화 전후 측정 시간과 단축률](history.svg)

초기 기록은 시료의 연도를 확인할 수 없어 A·B 구분 없이 Complex PDF로 표기했다. 각 행은 **해당 변경 직전과 직후**를 비교한다. 단축률은 (변경 전 − 변경 후) ÷ 변경 전이다. 음수는 느려진 경우다. 초기와 최신 DX12 빌드에서 같은 조건으로 잰 전체 화면 기록이 없어 누적 배수는 계산하지 않았다.

## 측정 조건과 원본

- **1.29.3~1.29.4** · 확인한 가장 이른 비교 기록. Intel Iris Xe, 1,280×900, 같은 Complex PDF 장면의 제출 중앙값. [장면 재사용](https://github.com/loselessss/Leaflet/commit/c998b264) · [마스크 범위](https://github.com/loselessss/Leaflet/commit/8f6caac0)
- **1.37.0~1.37.3** · [정밀 화면](https://github.com/loselessss/Leaflet/blob/6208a88fc67db982912b862e957a085666fd38c9/docs/benchmarks/GPU_PIPELINE_BENCHMARK_2026-10-19.md)은 15회 중앙값. [Rust 컴파일러](../architecture/RUST_SCENE_COMPILER_REWRITE.md)는 PDF 열기부터 1,200×900 맞춤 화면 읽기까지 5회 중앙값. Complex PDF A 장면 메모리도 9.07 → 3.07 MiB로 줄었다.
- **1.39.2~1.39.3** · [JPEG](https://github.com/loselessss/Leaflet/blob/6208a88fc67db982912b862e957a085666fd38c9/docs/benchmarks/JPEG_GPU_PREPARATION_2026-11-13.md)는 4배 해상도 자원 준비부터 첫 프레임 읽기까지다. 1배에서는 16.03 → 16.46ms였다. [스크롤](https://github.com/loselessss/Leaflet/blob/6208a88fc67db982912b862e957a085666fd38c9/docs/benchmarks/GPU_PAN_TILES_2026-11-17.md)은 16ms마다 24px 이동하며 첫 선명한 타일이 보이기까지 측정했다.
- **1.41.0** · [실제 리더](https://github.com/loselessss/Leaflet/blob/e972112bf64968e897180d2f43adcaad3a248d1b/docs/benchmarks/README.md)에서 100 → 300% 확대 시작부터 첫 선명한 프레임 제출까지 5회 중앙값. D2D, 1,280×800, 디스크 캐시 끔. 변경 후 범위는 1,358~3,445ms였다.
- **1.41.3** · 2026-12-14 로컬 i5-1334U. 학술 논문 2쪽의 장면 컴파일만 측정했다. 새 프로세스에서 `LEAFLET_GLYPH_REFS`를 끔·켬·켬·끔 순으로 실행해 각 2회 예열 후 24회 중앙값을 구하고 조건별 두 중앙값을 평균했다. 논문·영문·한글 시료에서 입력 크기는 74~81% 줄었고 최종 패킷 해시는 각각 일치했다.
