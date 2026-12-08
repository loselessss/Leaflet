# 구조 / Architecture

## Leaflet 1.41.1 개발 버전 / Development version

- 독립 실행판은 리더와 편집기를 별도 프로세스로 엽니다. 다른 앱은 리더 API를 통해 모듈을 사용할 수 있습니다.
- PDF는 MuPDF에서 해석합니다. Rust 오케스트레이터는 준비 작업의 크기와 리소스 의존성을 계산합니다. Direct2D의 화면 스케줄러는 재사용 영역과 새로 그릴 영역을 나눈 뒤 타일을 배정합니다. [Windows 렌더러](WINDOWS_RENDERING_BACKEND.md)
- 장면 재사용에는 압축 RAM 캐시와 선택적 SQLite 스크래치 캐시를 사용합니다. 신규 디스크 캐시 기본값은 1 GiB입니다. GPU에 업로드한 자원에는 별도 예산을 적용합니다.
- OCR은 별도 프로세스에서 실행합니다. 문서 읽기 순서 분석도 요청 시 전용 작업자로 실행합니다.

## 구성별 문서 / Components

- [리더 API / Reader integration](READER_INTEGRATION.md)
- [Windows 렌더러 / Windows rendering](WINDOWS_RENDERING_BACKEND.md)
- [백그라운드 장면 준비 / Background scene preparation](BACKGROUND_SCENE_PREFETCH.md)
- [프로세스 격리 / Process isolation](PROCESS_ISOLATION.md)
- [Rust 장면 컴파일러 / Rust scene compiler](RUST_SCENE_COMPILER_REWRITE.md)

[설계 계획 / Plans](../plans/PLAN.md)
