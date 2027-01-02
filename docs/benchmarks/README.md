# sPDF → Leaflet 성능 변화 · 1.29.3~1.41.6

**초기 Complex PDF의 장면 제출 시간은 211.05 → 210.29 → 47.67ms로 77.4% 줄었다.** 네이티브 장면 재사용만으로는 0.4% 줄었고, 마스크 합성 범위를 실제 표시 영역으로 좁히면서 대부분의 개선이 나왔다. 2026-12-24 기준 DX12 컴퓨트 타일 경로는 같은 Complex PDF A 벡터 구간에서 Direct2D 대비 **1.0배에서 82.5%(18.35 → 3.22ms)**, **3.0배에서 68.6%(20.99 → 6.60ms)** 더 빨랐다.

![버전별 렌더링 최적화 전후 측정 시간과 단축률](history.svg)

초기 기록은 시료의 연도를 확인할 수 없어 A·B 구분 없이 Complex PDF로 표기했다. 각 행은 **해당 변경 직전과 직후**(또는 표기된 백엔드 비교)를 나타낸다. 단축률은 (변경 전 − 변경 후) ÷ 변경 전이다. 음수는 느려진 경우다. 초기와 최신 DX12 빌드에서 같은 조건으로 잰 전체 화면 기록이 없어 누적 배수는 계산하지 않았다.

## 측정 조건과 원본

- **1.29.3~1.29.4** · 확인한 가장 이른 비교 기록. Intel Iris Xe, 1,280×900, 같은 Complex PDF 장면의 제출 중앙값. [장면 재사용](https://github.com/loselessss/Leaflet/commit/c998b264) · [마스크 범위](https://github.com/loselessss/Leaflet/commit/8f6caac0)
- **1.37.0~1.37.3** · [정밀 화면](https://github.com/loselessss/Leaflet/blob/6208a88fc67db982912b862e957a085666fd38c9/docs/benchmarks/GPU_PIPELINE_BENCHMARK_2026-10-19.md)은 15회 중앙값. [Rust 컴파일러](../architecture/RUST_SCENE_COMPILER_REWRITE.md)는 PDF 열기부터 1,200×900 맞춤 화면 읽기까지 5회 중앙값. Complex PDF A 장면 메모리도 9.07 → 3.07 MiB로 줄었다.
- **1.39.2~1.39.3** · [JPEG](https://github.com/loselessss/Leaflet/blob/6208a88fc67db982912b862e957a085666fd38c9/docs/benchmarks/JPEG_GPU_PREPARATION_2026-11-13.md)는 4배 해상도 자원 준비부터 첫 프레임 읽기까지다. 1배에서는 16.03 → 16.46ms였다. [스크롤](https://github.com/loselessss/Leaflet/blob/6208a88fc67db982912b862e957a085666fd38c9/docs/benchmarks/GPU_PAN_TILES_2026-11-17.md)은 16ms마다 24px 이동하며 첫 선명한 타일이 보이기까지 측정했다.
- **1.41.0** · [실제 리더](https://github.com/loselessss/Leaflet/blob/e972112bf64968e897180d2f43adcaad3a248d1b/docs/benchmarks/README.md)에서 100 → 300% 확대 시작부터 첫 선명한 프레임 제출까지 5회 중앙값. D2D, 1,280×800, 디스크 캐시 끔. 변경 후 범위는 1,358~3,445ms였다.
- **1.41.3** · 2026-12-14 로컬 i5-1334U. 학술 논문 2쪽의 장면 컴파일만 측정했다. 새 프로세스에서 `LEAFLET_GLYPH_REFS`를 끔·켬·켬·끔 순으로 실행해 각 2회 예열 후 24회 중앙값을 구하고 조건별 두 중앙값을 평균했다. 논문·영문·한글 시료에서 입력 크기는 74~81% 줄었고 최종 패킷 해시는 각각 일치했다.
- **1.41.5** · 2026-12-24 로컬 Windows x64 (`leaflet-qt.exe --raster-worker`, `LRW1` 익명 파이프). `Poster_ACB2015 인쇄용.pdf` 1,684×2,384 CMYK 교정 래스터, 2회 예열 후 5회 중앙값. 단일 워커 전체 페이지 `713.6ms`(범위 `707.6~761.9ms`) → 4개 워커 4밴드 가로 분할(`1,684×596~597` × 4) `633.0ms`(범위 `601.7~646.0ms`)로 **11.3% 단축**.
- **1.41.6** · 2026-12-24 로컬 Intel(R) Iris(R) Xe Graphics. `tools/benchmarks/benchmark_dx12_compute_tiles.py`로 `Poster_ACB2015 인쇄용.pdf` 구간 `4596:5377`(781 명령, `aa=auto`, 15회 중앙값)을 비교했다.
  - 1.0배 (`77×42`): Direct2D `18.35ms`(`sharp_ready` `14.28ms`) → DX12 `3.22ms`(`draw_gpu` `2.83ms`, CPU readback 포함 `3.27ms`), **82.5% 단축**, 픽셀 차이 `0`(`max_channel_delta = 0`).
  - 3.0배 (`199×94`): Direct2D `20.99ms`(`sharp_ready` `16.20ms`) → DX12 `6.60ms`(`draw_gpu` `6.13ms`, CPU readback 포함 `6.66ms`), **68.6% 단축**, 차이 픽셀 `12/18,706`(`max_channel_delta = 1`, `pixels_gt10 = 0`, `mean_ink_max_channel_delta = 0.002`).

## 1.41.6 독립 GPU 장면 워커 컴파일 (1배율, 5회 중앙값)

`leaflet-gpu-scene-worker.exe` 콜드 컴파일 기준(2026-12-24):

| 시료 | 페이지 | 패킷 크기 | `--transfer-workers 1` | `--transfer-workers 2` | 변화 |
|---|---:|---:|---:|---:|---:|
| Complex PDF A (`ACB2015`) | 1 | 2.75 MiB (`2,884,573 B`) | 679.3 ms | 643.5 ms | 5.3% 단축 |
| Complex PDF B (`ACB2019`) | 1 | 2.59 MiB (`2,720,903 B`) | 501.9 ms | 502.1 ms | 0.0% |
| Brochure (`더모아젠 리플렛`) | 1 | 1.69 MiB (`1,774,577 B`) | 799.4 ms | 806.6 ms | -0.9% |
| Academic Paper (`jabc-68-22`) | 2 | 125 KiB (`128,335 B`) | 91.3 ms | 85.7 ms | 6.1% 단축 |

## 설치 파일 용량 변화 (1.41.3~1.45.1)

GitHub Releases 공식 배포 설치 파일 기준:

| 버전 | 설치 파일 크기 | 바이트 | 비고 |
|---|---:|---:|---|
| `v1.41.3` | 140.29 MiB | 147,106,136 B | PyQt5 + Python 리더 셸 |
| `v1.41.4` | 125.04 MiB | 131,116,215 B | 런타임 정리 |
| `v1.41.5` | 130.17 MiB | 136,493,473 B | 독립 Qt 6 런타임 + `rhwp.exe` + 오프라인 한국어 OCR 모델 |
| `v1.41.6` | 107.34 MiB | 112,552,287 B | 미사용 `dxcompiler.dll`·`dxil.dll`·레이아웃 ONNX·중복 패키지 제거 (`1.41.3` 대비 -23.5%, `1.41.5` 대비 -17.5%) |
| `v1.45.0` | 51.24 MiB | 53,724,596 B | 순수 네이티브 Qt `6.12.1 LTS` + `leaflet-editor.exe`·`leaflet-ocr.exe` 전환 및 `Qt6Core.dll` 공유 |
| `v1.45.1` | **51.34 MiB** | 53,831,452 B | `.epub` 연결·아이콘·리본/선택 UI 추가 (`1.41.3` 대비 **-63.4%**) |

## 벤치마크 스크립트

성능 측정·감사 스크립트는 `tools/benchmarks/`에 모여 있습니다. 예: `python -m tools.benchmarks.benchmark_dx12_compute_tiles --help`

- 채택·검증 기준: [GPU 장면 컴파일러 벤치마킹 · 채택 기준](../architecture/README.md#gpu-장면-컴파일러-구조-및-벤치마킹-기준)
