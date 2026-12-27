# Changelog

## 미배포 (1.43.3)

## 1.43.2 - 2026-12-27

### 버그 수정

- **다중 검색 적중 시 앱이 즉시 종료되던 치명적 스택 버퍼 오버플로우**를 수정했습니다(`fz_search_stext_page`의 `hit_mark` 배열 버퍼 크기를 결과 상한과 일치시킴).
- **세로가 긴 PDF 페이지 검색/썸네일 표시 시 스크롤바 토글 무한 재귀로 스택 오버플로(`0xC00000FD`) 종료되던 문제**를 수정했습니다(`ThumbnailList` 안정 폭 계산·지연 레이아웃·재진입 가드 적용).
- **서명/도장 캔버스 배치** 시 완료 이벤트보다 오버레이 모드 해제가 먼저 실행되어 삽입이 무시되던 문제를 수정했습니다.
- **암호화 PDF 복사·인쇄 제한 우회**를 차단하고(텍스트 선택·단어 선택·읽기 순서 복사 폴백·인쇄), **인쇄 취소 시 부분 출력물**이 전송되던 문제(`painter.end()` 이전 `abort()` 호출), **앱 종료 시 `RasterWorkerPool::shutdown()` 무한 대기**, **멀티 모니터 `WM_DPICHANGED` HiDPI 스케일링 차단** 문제를 수정했습니다.
- 화면 갱신 중 반복 호출되던 `PdfBridge::isEncrypted` 디스크 오픈을 파일 메타데이터 기반으로 캐싱하고 별도 잠금으로 분리해 `paintEvent` 경합 프리징을 완화했습니다.
- 검색 결과 썸네일 모드에서 필터링된 페이지 그림이 흰 빈 칸으로 남던 문제를 수정했습니다(보이는 비숨김 썸네일 행 기준 지연 로딩 및 크기 동기화).
- 검색 필터 전환 시 숨겨진 행 때문에 썸네일 선택이 다른 페이지로 튀던 문제, 디바운스(`180ms`) 중 `Enter` 입력 시 이전 검색 결과를 순회하던 문제, 연속 스크롤 모드에서 검색 이동 후 현재 페이지 번호가 갱신되지 않던 문제를 수정했습니다.
- 검색 청크 단위를 4페이지에서 1페이지로 줄여 긴 다페이지 PDF 검색 중에도 클릭·스크롤·호버 반응성을 개선했습니다.

## 1.43.1 - 2026-12-27

### 개선

- **주석 관리 창**을 독립 비모달 창으로 개편해 내용·하이라이트 원문·작성자 검색창, 유형 필터(전체/메모/하이라이트/기타), 4열 정렬 테이블(페이지·유형·내용/원문·작성자), 하단 상세 내용 분할창, 페이지 단위 점진 로딩, 마크업 주석(하이라이트·밑줄·취소선·물결 밑줄) 코멘트 수정, 창 내 실행 취소/다시 실행/저장, 우클릭 메뉴 및 `Delete` 삭제를 지원합니다.
- **읽기 순서로 복사**(`Ctrl+Shift+C`)를 선택 영역뿐 아니라 선택 없는 상태의 **현재 페이지 전체 복사**까지 지원하도록 확장하고, 전폭 제목·초록이 포함된 다단 문서도 열 단위로 끊기지 않고 정확히 정렬하는 재귀 XY-Cut 알고리즘으로 개선했습니다(복사 제한 암호화 문서 차단 준수).
- **페이지 구성기**에 지연 썸네일 로딩, 외부 PDF 파일 드래그 앤 드롭 삽입(파란 삽입선 표시 및 첫 페이지 앞 삽입 포함), **선택 복제**(`Ctrl+D`), **순서 뒤집기**, **선택 메뉴**(전체/홀수 쪽/짝수 쪽/반전/해제), 우클릭 메뉴 및 단축키(`Delete`, `Ctrl+Z/Y`, `Ctrl+A`, `Ctrl+S`)를 추가했습니다.

### 버그 수정

- 다페이지 PDF 검색 시 UI가 멈추던 문제를 수정했습니다. 문서를 한 번만 열어 4페이지 청크 단위로 검색하고, 연속 입력 시 이전 검색을 즉시 취소하며 단일 검색 스레드로 직렬화하고 진행률(`검색 중...`)을 표시합니다. 또한 검색 시 적중 페이지 썸네일에 **붉은색 박스**를 즉시 표시하고, 원하는 박스를 클릭하면 해당 위치로 바로 이동하도록 복원했습니다.

## 1.43.0 - 2026-12-27

### 새 기능

- **PDF 양식(AcroForm) 직접 입력 · 저장**을 지원합니다. 텍스트(한글·여러 줄 포함)·체크박스·라디오 버튼·드롭다운·목록 상자 필드를 리더 및 편집기에서 클릭해 바로 채우고 저장할 수 있으며, 양식 안내 배너와 필드 강조 표시 토글을 제공합니다.
- **서명 / 도장 삽입**(`Ctrl+Shift+S`, 편집기 명령 모음 **서명/도장**)을 추가했습니다. 마우스/펜 직접 그리기, 이미지 불러오기(배경 자동 투명화·민감도·여백 자르기), 최근 서명/도장 보관함, 투명도 조절, 실시간 미리보기 기반 클릭·드래그 배치(Shift 자유 비율) 및 서명 필드 원클릭 삽입을 지원하며, 편집기에서는 실행 취소/다시 실행과 복구 기록에 함께 포함됩니다.
- **PDF/A 규격 감지 · 읽기 전용 보호 및 PDF/A-2b 저장**을 추가했습니다. PDF/A 문서(XMP `pdfaid` 및 `/OutputIntents` 기반 판별)를 열면 상단 안내 배너와 함께 읽기 전용으로 보호하고(**편집 사용** 버튼으로 잠금 해제 가능, 편집기 진입 시 확인 안내), 리더 **파일 → PDF/A로 저장...**, 편집기 **파일/저장 메뉴 → PDF/A로 저장...** 및 **옵션 저장**의 **PDF/A-2b 보존 표준으로 저장** 체크박스를 통해 sRGB ICC 출력 의도 및 비압축 XMP 메타데이터가 포함된 PDF/A-2b 사본을 저장할 수 있습니다(암호화 문서는 규격상 차단).

### 개선

- **GitHub 업데이트 창 및 백그라운드 무음 설치 기능을 복원했습니다.** 언어별(`ko`/`en`) 릴리스 노트만 추출해 Markdown으로 렌더링하고, GitHub 도메인·파일 크기·SHA-256 무결성 검증, 디스크 스트리밍 다운로드, 실제 파일 용량·속도(`MB/s`)·**릴리스 페이지** 버튼, 설치 범위(`HKCU`/`HKLM`) 감지 기반 백그라운드 다운로드 및 마지막 창 종료 시 무음 설치(`/VERYSILENT /LEAFLETPID`), 데이터 요금제 안내(실제 파일 용량 표시)를 제공합니다.
- **리더 비파괴 주석 세션**, **HWPX 본문·표 셀·메모 직접 편집**, **편집기 인라인 텍스트 편집(글꼴·TTF/OTF·색상)**, **개체 배치 모드(기존 PDF 이미지 이동·삭제, 사각형/이미지 추가, 자석 정렬 안내선 및 mm 속성 패널)**, **한/영 상세 도움말 및 영어 UI 번역 연결**을 복원했습니다.
- **스캔 PDF 검색 OCR 안내 및 검색 결과 썸네일 필터**를 추가했습니다. 텍스트 없는 스캔 문서에서 검색 결과가 없으면 문서 OCR 안내 배너를 표시하며, 검색 패널의 **썸네일** 토글로 검색 적중 페이지만 회전 보정된 강조 표시와 함께 걸러 볼 수 있습니다.
- **실시간 렌더러 전환 및 캐시 설정 메뉴**(`보기 → 표시 및 렌더링 → 캐시 설정`)를 추가해 열려 있는 리더·편집기 창에 즉시 반영하고, GPU를 사용할 수 없는 환경에서는 CPU 모드로 안전하게 유지합니다.
- **원본 PDF 비수정 주석 사이드카 자동저장**(`<파일>.spdf-annotations.json`, SHA-256 검증 및 재열기 자동 복원)과 **리더 → 편집기 전환 시 미저장 주석 처리 선택 창**(저장·버리기·취소) 및 저장 후 뷰 위치 유지 새로고침을 추가했습니다.
- **전체 영어 UI 카탈로그 연결 및 한국어 표준 대화상자 버튼**(`저장`, `취소`, `저장 안 함` 등) 번역 로딩을 보완했습니다(`SPDF_UI_LANGUAGE` 환경 변수 우선 지원).

### 버그 수정

- 회전된 PDF 페이지(`90°`/`180°`/`270°`)를 여백 자르기(`crop_pages`)할 때 표시 좌표를 PDF `CropBox` 좌표로 역회전하지 않아 잘림 영역이 벗어나던 문제를 수정했습니다.
- 편집기 저장 후 리더가 다시 불러올 때 임시 작업 경로 대신 원본 파일 경로에서 새로고침하고, 미저장 주석이 있는 경우 다시 적용해 유실되지 않도록 수정했습니다.
- 열람 암호가 없는 PDF에 `/Encrypt` 사전만 들어 있을 때 수정 권한(`FZ_PERMISSION_EDIT`)이 있음에도 편집이 거절되던 문제를 수정하고, 열람 암호 인증 시 편집 작업 프로세스에도 암호를 전달하도록 개선했습니다.
- 편집기 도구 모음의 말줄임표 깨짐(`리더로...아가기`, `텍스...수정` 등)과 드롭다운 화살표 크기 불일치를 수정해 리더와 동일한 아이콘 전용 디자인 및 단일 `chevron_down` 벡터 화살표로 통일하고, **리더로 돌아가기** 버튼만 전체 문구를 유지하도록 했습니다.
- 편집기를 열 때 별도 OS 창을 띄우지 않고 같은 창 안에서 전환하도록 변경했으며, 편집기에서 **페이지 구성기** 및 **문서 OCR**을 열 때 임시 파일명(`original.pdf`) 대신 실제 문서 파일명을 표시하고 페이지 구성기 썸네일 카드의 페이지 번호 겹침과 아이콘 전용 도구 모음을 수정했습니다.
- **탭 단위 편집기 관리**로 전환해 편집기에서도 상단 탭 바를 그대로 유지하고 탭별로 독립된 리더/편집 상태를 오갈 수 있도록 개선했습니다(편집 중인 탭 닫기·앱 종료 시 **적용** / **미적용** / **취소** 3버튼 한국어 선택 창 제공).
- **편집기 더블클릭 캔버스 인라인 텍스트 편집**을 추가해 별도 팝업 창 없이 글자를 더블클릭하면 페이지 위에서 바로 입력·서식 조절(글꼴·크기·색상·배경 정리)이 가능하도록 개선했습니다.
- PDF/A 보호 배너와 편집 모드 배너가 세로로 크게 늘어나던 문제를 고정 슬림 높이(`최대 36px`)로 수정하고, 저장된 언어 설정이 없을 때 한국어 Windows 환경에서 기본 UI 언어가 영어로 떨어져 `Close`가 노출되던 문제를 수정했습니다.
- 문서 수정이 거절될 때 단순 거절 문구 대신 **소유자 암호 암호화 방식(`128-bit RC4` 등), 허용된 권한, 제한된 권한**을 안내 창에 함께 표시하고, 편집 제한 문서는 편집기 진입 전 즉시 원인을 알리도록 개선했습니다.
- **한/영 다국어 번역 완전 적용**: 리더·편집기·대화상자·작업 프로세스(편집/OCR) 전체 UI 문자열을 번역 카탈로그로 통합해 영어판에서 남던 한글과 한글판에서 남던 영문 오류 메시지·색상 선택 창·표준 버튼·입력창 우클릭 메뉴를 모두 정리했습니다.

## 1.42.0 - 2026-12-25

### 새 기능

- 암호로 보호된 PDF도 CPU 강제 전환 없이 **GPU 직접 렌더링**을 지원합니다. 암호와 장면 데이터는 익명 메모리 파이프로만 주고받아 `%TEMP%` 임시 파일과 홈 미리보기 PNG 캐시를 남기지 않으며, 열람 암호가 있는 문서는 Windows 내장 `AES-256-GCM`(`PBKDF2-HMAC-SHA256`)으로 암호화된 SQLite 디스크 캐시를 사용해 다시 열 때도 빠르게 표시됩니다.

### 개선

- PDF 편집기를 리더와 동일한 Fluent 디자인의 독립 작업 창으로 개편했습니다(아이콘 명령 표시줄, 왼쪽 패널/미리보기, 페이지 이동·확대/축소 상태 표시줄, 다크/라이트 테마 실시간 동기화, 작업 모드 안내 배너, 비모달 실행 및 동일 문서 창 재사용).
- 문서 OCR 창을 미리보기 기반 작업 공간으로 개편해 페이지별 실시간 미리보기·원본 비교와 장별 밝기/대비 보정(흐린 스캔·어두운 스캔 프리셋 및 선택 페이지 일괄 적용)을 지원합니다.
- 편집기에서 페이지 위 텍스트를 직접 클릭해 수정·추가하고, 여백 자르기 영역을 마우스로 드래그해 미리 보며 자를 수 있도록 개선했으며, 스캔 PDF 텍스트 교체 시 주변 배경색을 자동 샘플링해 기존 이미지 글자를 덮는 배경 정리를 지원합니다.

### 성능 개선

- 편집기에 상주 작업 프로세스(`--daemon`), 직전 결과 기반 증분 편집, 스냅샷 기반 즉시 실행 취소/다시 실행, 텍스트 영역 조회 캐시, 편집된 페이지 썸네일 부분 갱신 및 리더 장면 서비스 공유를 적용해 편집 체감 속도를 크게 개선했습니다.
- PDF 편집·도구 백엔드를 독립 네이티브 실행 파일로 전환해 편집 및 압축·병합·분할 기동 속도를 개선했습니다.
- 오프라인 OCR 워커를 독립 네이티브 실행 파일로 전환해 인식 속도와 배포 용량을 크게 개선하고, 내장 OCR을 기본 오프라인 엔진으로 단순화했습니다.
- PyInstaller 번들과 Python/OpenCV 런타임을 배포본에서 완전히 제거해 배포 폴더 용량을 약 71%(464 MiB → 135 MiB) 절감했습니다.

## 1.41.8 - 2026-12-24

### 개선

- Windows 배터리 절약 모드와 배터리 구동 상태를 자동 감지하도록 개선했습니다(배터리/절약 모드에서 저전력 GPU 우선 선택, 백그라운드 워커 EcoQoS 및 동시성 축소, VSync 고정, 다음 페이지 선제 프리페치 생략, 스크롤/줌 안정화 지연 완화, 창 최소화 시 홈 미리보기 일시 정지). 데스크탑 및 전원 연결 노트북의 동작과 성능은 기존과 동일합니다.
- 데이터 요금제(종량제·테더링) 연결 시 자동 업데이트 확인과 업데이트 안내 창 표시를 건너뛰도록 개선했습니다(**도움말 → 업데이트 확인...** 수동 확인은 그대로 사용할 수 있습니다).
- 정밀 터치패드 2손가락 부드러운 스크롤·핀치 확대/축소, 마우스 뒤로/앞으로 버튼 보기 기록 이동, `Ctrl+Tab`/`Ctrl+Shift+Tab` 탭 순환 및 탭 휠 클릭 닫기, 진단 표시줄 절전 모드 표기, 데이터 요금제 중 수동 업데이트 안내 문구를 추가했습니다.
- 첫 화면 즐겨찾기 카드를 마우스로 드래그해 순서를 변경하고 저장할 수 있도록 지원하며, 즐겨찾기 메뉴에도 같은 순서를 반영합니다.
- Windows 11 **최고의 전원 효율성** 전원 모드 감지 및 실시간 전원 상태 전환(`전원 · 성능` / `전원 · 절전` / `배터리 · 성능` / `배터리 · 절전` 및 절전 원인 툴팁), 상태 표시줄 확대/축소 `[ − ] [ % ] [ + ]` 벡터 아이콘 버튼 및 하단 그림자 없는 평면 입력창, 회색조 탭 닫기(`×`) 버튼, 화면에서 가장 많이 보이는 페이지 기준 단일 페이지 표기, 정상 창 종료 시 열려 있던 탭 정리(문서별 읽기 위치·비정상 종료/업데이트 복원은 유지)를 개선했습니다.

### 버그 수정

- 문서에서 찾기 입력창의 돋보기·지우기 아이콘이 아래로 치우치던 문제와 사이드바 헤더 정렬을 수정했습니다.

### 성능 개선

- Direct2D 렌더러 내부 `SceneCommand` 구조체의 멤버 정렬과 패딩을 정리해 메모리 배치 효율을 개선했습니다.

## 1.41.7 - 2026-12-24

### 개선

- 첫 화면의 즐겨찾기·최근 파일 썸네일 카드에 마우스를 올릴 때 전체 파일 경로 툴팁이 표시되지 않도록 제거했습니다.

### 버그 수정

- 확대 후 축소하거나 화면을 이동할 때 일부 영역만 먼저 표시되고 나머지가 잠시 비어 보이던 문제를 수정했습니다(백그라운드 선명화 아틀라스 요청 시점 수정, 부분 덧그리기 순서 수정, 전체 페이지 베이스 장면 유지 및 이동 여유 영역 확대).

## 1.41.6 - 2026-12-23

### 새 기능

- 종료 시 열어 둔 탭·활성 탭·창 크기/위치와 문서별 마지막 읽은 페이지·배율·스크롤 위치·회전·두 장 보기 상태를 자동 저장하고 다음 실행에서 복원합니다. 닫은 탭 다시 열기(`Ctrl+Shift+T`)도 마지막 보기 상태를 함께 복원합니다.
- 탐색기에서 문서를 더블클릭하면 이미 열려 있는 Leaflet 창에 새 탭으로 추가되며, **파일 → 새 창(`Ctrl+Shift+N`)**, 탭 우클릭 **새 창으로 탭 이동**, 탭을 바 밖으로 끌어 분리하기를 지원합니다.
- 암호로 보호된 PDF 문서를 열 때 암호 입력 창을 띄워 열람할 수 있도록 지원합니다.
- `.ai`·`.eps` 파일 열기와 **파일 열기** 다중 선택을 다시 지원합니다.
- **도움말**에 **오픈소스 라이선스...**·**업데이트 확인...**·스크롤 가능한 상세 사용법(`F1`)을 추가하고, **환경설정**에 **PDF 기본 앱 / 브라우저 설정...** 대화상자를 복원했습니다(독립 실행판은 24시간 간격 자동 업데이트 확인 지원).
- PDF 문서 내 페이지 이동 링크와 외부 웹/메일 링크 열기(`Ctrl+Click` 또는 손 도구 클릭), 더블클릭 단어 선택, 다단 문서를 지원하는 **읽기 순서로 복사(`Ctrl+Shift+C`)**를 추가했습니다.
- 리더에서 바로 **선택 영역 하이라이트(`Ctrl+H`)**, **메모 추가(`Ctrl+M`)**, **주석 관리(`Ctrl+Shift+M`)**와 **책갈피 편집**(`Ctrl+B` 추가, 우클릭 이름 바꾸기·삭제·순서 이동·TXT 가져오기)을 지원합니다.
- **도구** 메뉴에 **페이지 구성기(`Ctrl+Shift+P`, Fluent UI · 다중 PDF 병합·범위 분할 통합)**, **문서 OCR(`Ctrl+Shift+R`, 진행률·취소·엔진 선택)**, **PDF 압축**, **PDF → 이미지**, **이미지 → PDF**, **옵션 저장 / 이미지 PDF**를 추가했습니다.
- PDF 편집기에 **저장(`Ctrl+S`)**, **여백 자르기**, **캔버스 크기/도련 설정**, **제본/접지 안내선**, **워터마크**, **글자 크기 포함 텍스트 수정**, **비정상 종료 시 편집본 복구**를 추가했습니다.
- HWP/HWPX 열람 시 **파일 → PDF로 내보내기...**와 원본 파일 변경 자동 새로고침을 지원합니다.

### 버그 수정

- 실행 파일에 앱 아이콘 및 버전 리소스를 내장하고 설치 경로(`_internal/assets`)에서도 아이콘·라이선스 파일을 정확히 찾도록 수정해 작업 표시줄과 Alt+Tab에 기본 아이콘이 표시되던 문제를 해결했습니다.
- 창 제목, 홈 화면 버전 표기, 정보 대화상자 등에서 내부 기술 문구를 제거해 깔끔한 제품명과 버전만 표시하도록 정리했습니다.
- 홈 화면 미리보기와 GPU 장면 디스크 캐시를 실제로 저장·재사용하도록 연결했습니다.
- 고해상도 포스터·문서에서 확대 후 프레젠테이션 모드(`F5`)에 진입하거나 나올 때 장면이 잘려 깨지거나 창 상태·배율·스크롤 위치가 어긋나던 문제를 수정했습니다.

### 개선

- 최근 파일 메뉴(최대 30개, 상위 폴더명 표시·목록 지우기), 즐겨찾기 메뉴(현재 파일 추가/제거), 탭 우클릭 메뉴(인쇄·오른쪽 탭 닫기·새 창으로 이동), `Alt+휠` 1% 미세 확대/축소, 홈 화면 없는 파일 제거 안내, 내장 모드 홈 기록 숨김을 복원했습니다.
- 런타임에 사용하지 않는 `dxcompiler.dll`·`dxil.dll`, 미사용 레이아웃 ONNX 모델, 중복 패키지(`_path_packer`, 편집기 측 `numpy`)를 배포에서 제외해 설치 파일 용량을 대폭 줄였습니다.
- 표시 언어 설정(한국어/English), Firefox PDF 기본 뷰어 정책 토글, 왼쪽 패널 **페이지 번호 목록**, **렌더링 진단 정보 복사**, 모니터 간 DPI 전환(`WM_DPICHANGED`) 개선을 추가했습니다.
- **보기** 메뉴를 하위 그룹(**확대 / 축소**, **페이지 이동**, **페이지 배치 · 회전**, **마우스 도구**, **표시 및 렌더링**)으로 정리하고, **표시 색상** 메뉴 아이콘 추가 및 **도움말** 메뉴의 중복 **환경설정** 항목 제거, 첫 화면 카드의 별 아이콘 클릭 즐겨찾기 추가/해제를 지원합니다.
- 다중 페이지 PDF에서 GPU 장면 디스크 캐시 키에 페이지 번호가 누락되던 문제를 수정했습니다.

## 1.41.5 - 2026-12-21

### 새 기능

- Qt 6 보기 메뉴에 표시 색상 설정을 추가했습니다. 기본값은 문서에 따라이며 CMYK와 RGB를 직접 선택할 수도 있습니다.
- Qt 6에서 PDF 페이지 관리, 텍스트 수정, 메모, 책갈피, 워터마크, 현재 페이지 OCR과 다른 이름으로 저장을 지원합니다. 실행 취소와 다시 실행은 원본 복사본을 기준으로 동작합니다.
- 개발용 함수 검사기를 별도 Qt 6 프로세스로 실행하고 0.5초마다 측정 이벤트를 전달합니다. 실시간·누적 탭에서 모듈별 호출 트리, 함수별 통계, 타임라인과 메모리 사용량을 확인할 수 있습니다. 외부 연동용 AppWindow는 독립 Qt 6 창을 실행하며 기존 위젯 삽입 방식과 호환되지 않습니다.
- 구형 바이너리 **한글(`.hwp`, HWP 5.x)** 문서 열람을 추가했습니다. 네이티브 Qt 6 GPU 리더 셸과 PyQt5 셸 모두에서 내장 `rhwp.exe` 엔진으로 `.hwp` 문서를 열어 읽기·검색·복사·인쇄·PDF 저장할 수 있습니다(원본 `.hwp` 파일은 변경되지 않는 읽기 전용).

### 성능 개선

- 네이티브 Qt 6 리더 셸에 독립 `mupdfcpp64.dll` 컨텍스트를 사용하는 **멀티 프로세스 CPU 래스터 워커 풀(`--raster-worker`, 기본 2~4개)**을 복원해 단일 뮤텍스 직렬화 병목을 제거하고, GPU 장면 컴파일의 병렬 전송·준비 워커(`--transfer-workers 2`)를 다시 활성화했습니다. 함수 검사기에는 `CPU Worker #0`, `CPU Worker #1`처럼 워커별 모듈과 타임라인 레인으로 분리 표시합니다.
- 단일 페이지 CPU 래스터 및 선명 확대 렌더링을 워커 수만큼 가로 4밴드로 분할해 병렬 처리하고, 홈 화면 미리보기와 CPU 렌더 결과를 사이드바 1페이지 썸네일로 재사용해 중복 `썸네일 · p.1` 렌더링을 제거했으며, 홈 미리보기 큐를 파일 크기 내림차순(LPT)으로 정렬했습니다.
- GPU 모드에서 첫 화면을 열 때 `장면 준비`와 함께 불필요하게 실행되던 `CPU 래스터` 요청을 제거했습니다(GPU 실패/폴백 시에만 실행).

### 오류 수정

- 네이티브 Qt 6 리더 셸의 왼쪽 썸네일 목록 항목 간 여백(`4px`)과 내부 패딩을 기존 디자인과 동일하게 맞췄습니다.
- 프로그램 설치·업데이트 또는 Windows 세션 종료 과정에 Leaflet이 닫힐 때 GPU 세션 잠금이 남아 다음 실행에서 GPU 렌더링 실패로 오인하던 문제를 수정했습니다.

## 1.41.4 - 2026-12-17

### 새 기능

- **다른 이름으로 저장**의 저장 옵션에 **그림으로 저장 (텍스트·개체 편집 불가)** 옵션을 추가했습니다. 150·200·300 DPI 해상도를 선택해 모든 페이지를 평면 이미지 PDF로 저장할 수 있으며, 새 파일로 저장하면 열려 있는 편집 가능한 문서는 그대로 유지됩니다.
- 네이티브 Qt 6 GPU 리더 셸에 **환경설정(`Ctrl+,`)** 대화상자, **연속 스크롤 / 페이지별 보기 전환(`보기 → 페이지 넘김 방식` 및 리본 전환 버튼)**, **오버프린트(Overprint) 미리보기 포함 통합 인쇄(`Ctrl+P`)** 대화상자, **PDF 편집기 바로 전환(`Ctrl+E` · 홈 `편집기 열기`)**, 상태 표시줄 **페이지 번호 직접 입력 이동(`Ctrl+G`)** 및 백그라운드 비활성 스모크 실행 지원을 추가했습니다.

### 오류 수정

- DX12 GPU 장면 임포트의 경로 세그먼트 상한(524,288)과 페이지 이미지 메모리 상한(64 MiB)을 확대하고 초과 단색 채우기를 자동 분할하며, 고배율 확대 시 가시 영역(`--viewport`)을 부분 재컴파일해 선명화하도록 개선했습니다.
- 네이티브 Qt 6 GPU 셸(`native/qt_shell`)의 GPU 장면 임포트와 CPU 폴백·확대 렌더링 오류를 수정했습니다.
  - GPU 장면 워커 결과 파서의 64바이트 `LFSW` 헤더 오프셋(`Invalid LFDC header`) 및 `LFZ1` 청크·LZ4 압축 이미지 임포트(`spdf_d2d_import_packed_rust_scene`)를 지원하고, 실패 시 정확한 HRESULT/DX12 미지원 사유를 표시합니다.
  - CMYK/ICC 색상 관리 문서와 휘도(Luminosity) 소프트 마스크가 포함된 PDF도 DX12 GPU 장면으로 바로 임포트되도록 색상·CMYK 환경 변수(`LEAFLET_DX12_COLOR_IMPORT`·`LEAFLET_DX12_CMYK`·`LEAFLET_CMYK_PAGE`)와 65×65×65 3D LUT(`spdf_d2d_set_luminosity_lut`) 업로드를 적용했습니다.
  - 페이지가 CPU 폴백으로 전환되거나 보이는 페이지에 CPU 폴백이 포함될 때 탭 제목 배지(`CPU` / `CPU+GPU`)가 실제 렌더링 경로와 일치하도록 동기화했습니다.
  - CPU 렌더링 및 CPU 폴백 페이지에서 확대 시 전체 페이지 저해상도 비트맵에 머무르지 않고, `leaflet_pdf_render_clip_bgra`로 화면에 보이는 영역만 최대 3200% 배율까지 고해상도로 다시 렌더링하도록 개선했습니다.
  - 여러 탭을 빠르게 오갈 때 숨겨진 탭의 DX12 표면과 대기 작업을 세대별로 즉시 정리해 화면 멈춤 현상을 수정했고, 확대 시 왼쪽 썸네일 패널에 파란색 현재 보기 영역 상자(클릭·드래그 이동 지원)를 복원했습니다.
- 고해상도 화면에서 3200% 확대 시 DX12 배율 제한으로 CPU 렌더링으로 전환되는 문제를 수정했습니다. GPU 오류로 CPU 렌더링으로 전환할 때 화면을 다시 구성해 확대·축소 결과가 표시되도록 했습니다.
- DX12에서 큰 내부 좌표를 사용하는 PDF의 선을 페이지 좌표로 변환한 뒤 검사하도록 수정했습니다.
- 인쇄 미리보기 및 실제 인쇄 시 `QPrinter::pageRect` 여백 오프셋이 `QPainter` 원점에 이중 적용되어 페이지가 우측 하단으로 밀리던 문제를 수정했습니다.

### 개선

- HWPX 미리보기 엔진(`rhwp.exe`)을 `native-skia`와 `pdf-import` 등 미사용 기능을 제외한 슬림 빌드로 전환해 실행 파일 용량을 `74.2 MB → 20.5 MB`로 줄이고, 설치 파일에서 미사용 PyQt5 모듈·플러그인과 디버그 심볼(`.pdb`)을 제외해 배포 용량을 절감했습니다.
- 개발 실행기(`run.py`, `run.pyw`, `run_profile.pyw`, `--native-qt`)에 PyQt와 Python UI 레이어 없이 동작하는 네이티브 C++ Qt 6 + DirectX 12 GPU 리더 셸(`native/qt_shell`)을 추가하고 기본 실행으로 연결했습니다(`--pyqt`로 기존 UI 전환 가능).
  - 프레임리스 창 + 통합 캡션 탭바(`WindowChrome`) 및 상단 메뉴바(`파일`·`편집`·`보기`·`도움말`), 컴팩트 리본 툴바(`다크 모드` 토글·좌/우 회전·찾기·즐겨찾기·왼쪽 패널 드롭다운·확대/축소·폭 맞춤·쪽 맞춤·두 장 보기·프레젠테이션·전체화면), 폭 맞춤·상하 여백 최소화 썸네일 패널과 사이드바 헤더/검색 패널(`페이지 미리보기`·`책갈피`·`문서에서 찾기`), 홈 화면(`~/.spdf.json` 첫 페이지 미리보기 카드·여유로운 카드 간격·최근 파일·즐겨찾기), 고해상도 순수 벡터 Fluent 아이콘과 라이트/다크 4종 테마(문서 포함/제외), 상태바 배율 스핀박스(`25%`~`3200%`) 및 렌더링 진단(경로·폴백 사유 툴팁), 첫 화면 자동 폭 맞춤, 일원화된 창 단축키(`Ctrl+O/F/W/C/A/=/−/0/9/1`, `Ctrl+[/]`, `F3/F5/F11`, `PgUp/PgDown`), GPU 문서 야간 모드, HWPX 미리보기(`rhwp.exe`) 등 기존 PyQt5 리더의 UI/UX를 동일하게 지원합니다.
- 개발 실행기에 PyQt 없이 PDF를 열고 페이지를 이동하거나 확대할 수 있는 Qt Quick 읽기 모드(`--qt`)를 추가했습니다.

### 성능 개선

- 변경되지 않은 PDF의 비공개 복사본을 벡터 워커가 재사용합니다. 같은 페이지를 확대하는 동안 새 화면이 준비될 때까지 이전 화면을 유지합니다.

- DX12 화면의 최종 명령 제출과 화면 표시, GPU 완료 대기를 별도 스레드로 옮겼습니다. 처리 중 들어온 화면 갱신 요청은 하나로 합칩니다.

- 확대·축소 중에는 썸네일과 주변 페이지 미리 읽기를 잠시 보류하고, 현재 화면에 필요한 타일과 선명화 작업을 우선 처리합니다.

- 마지막 읽기 위치와 업데이트 복구 파일을 별도 프로세스에서 저장합니다. 마지막 탭을 닫을 때 중복된 위치 저장과 홈 화면 갱신을 줄였습니다.

- 빈 창을 열 때 PDF 엔진과 편집기 로딩을 미루고, HWPX와 OCR 관련 모듈은 해당 기능을 사용할 때 불러오도록 변경했습니다.

### 기타

- 개발용 실행기에 `--adaptive-lod` 옵션을 추가했습니다. DX12에서 화면 이동 중 작은 직사각형의 그리기를 생략하고 정지 후 원본 정밀도로 복원하는 실험입니다. 기본 설정은 꺼짐입니다.

## 1.41.3 - 2026-12-14

### Improvements and fixes

- Fixed a DirectX 12 rendering failure on pages containing patterned Type 3 glyphs.
- Reused repeated glyph outlines to speed up page preparation.
- Documents with repeated GPU rendering failures now switch to CPU rendering.
- Improved parallel processing while zoomed in and color compositing for CMYK pages.
- CPU workers now stay available across documents. The sidebar and page organizer prioritize visible thumbnails and share them when disk caching is available.
- Corrected GPU compositor and tile labels and renamed the shared PDF raster worker.

## 1.41.2 - 2026-12-13

### 버그 수정

- 설치 바로가기에서 지정한 읽기·편집 모드를 Qt 6에서 올바르게 인식하도록 수정했습니다.
- OCR에서 한 줄의 단어 간격을 두 단으로 오인해 글자가 중복되거나 두 단 문서 하단이 누락되는 문제를 수정했습니다.

- Fixed a crash during GPU refinement when zooming into complex PDFs.
- Added transparent taskbar icons for light and dark themes in the Store package.
- Fixed a crash when opening or scrolling certain PDFs with GPU rendering.

## 1.41.1 - 2026-12-10

### 개선

- Probe optional DirectStorage support on startup and restore cached GPU vectors and sharp tiles directly to GPU resources when available.
- Run reader page layout, pointer mapping, zoom animation, and visible tile planning in Rust.
- Run the reader view and nearby-page prefetcher in Rust, including backend selection, worker scheduling, and CPU and GPU frame composition. Keep the existing reader import for integrations and show named Rust entry points in the development function inspector.
- Move the GPU surface, scene, and bitmap C ABI bindings (`GpuSurface`, `GpuScene`, `GpuBitmap`) into Rust FFI (`_path_packer`) and isolate `d2d_backend.py` as a lazy fallback and compatibility module.
- Present DX12-capable displays directly through a native DX12 SwapChain compositor (`IDXGISwapChain3`, batched `CopyTextureRegion` sharp atlases, solid/texture quad shaders, 3D night-mode LUT shader, and direct DX12 scene rendering) backed by a unified D3D12 device with dedicated Graphics, Compute, and Copy queues, unified VRAM budgeting, and a GPU-fence-synchronized zero-copy tile pool without `D3D11On12`. Keep the standalone Direct2D path for non-DX12 GPUs and fallback helpers, and report the active backend in renderer diagnostics.
- Complete the native DX12 compute pipeline with two-pass compact atomic binning, page-resident GPU scene reuse, spatial cell grids with analytic antialiasing, strokes, hairlines (including dashed hairlines), rotated/affine views, gradient meshes, patterns, premultiplied/backdrop bitmaps, non-separable blend modes (12..15), opacity groups, alpha masks, Luminosity 3D LUT soft masks, and backdrop-recovery blend groups (`COVERAGE`), while skipping upfront D2D COM resource creation on DX12 hardware.
- Replace the `Reader`/`Edit` tab prefix with the PDF's detected native color space and renderer badge by default (`[RGB/GPU]`, `[CMYK/GPU]`), with configurable `Tab status label` choices in View and Preferences.

### 버그 수정

- Show module, function and timeline views inside the existing live and cumulative profiler tabs, including elapsed time for pending and completed sharp rendering.
- Keep the selected profiler sort column and direction when new measurements arrive.
- Reorganize the development profiler around logical pipeline modules (`Parser`, `CPU Orchestrator`, `CPU Worker #0/#1…`, `GPU Upload`, `GPU Worker`, `Present`, `Editor`, `UI / App`) with rolled-up tree call/duration/share columns, adaptive units (`ns`/`µs`/`ms`/`s`), and CPU, FFI, worker, and DX12 GPU timelines.
- Allow startup when Windows denies access to the reader/editor communication pipe.
- Show GPU preparation status without reporting a CPU preview while the GPU scene is loading.
- Honor the development launcher's DX12 preference for supported sharp tiles and experimental paint. Enable it automatically in the profiling QA launcher.
- Reuse compiled GPU scenes across zoom changes and upload large viewport resources on the background worker to reduce stalls on complex illustrations.
- Report DX12 activity from the direct DX12 scene draw path and GPU backend probe so the status bar shows `DX12` instead of `D2D` and the renderer menu shows `GPU (DirectX 12)`.
- Expose internal native scene worker lanes (`CPU Worker #0..#3` scene preparation and path bounds) in the development profiler without double-counting.
- Fix D3D12 graphics/copy queue synchronization and in-flight tile/atlas lifetime hazards that caused `DXGI_ERROR_DEVICE_REMOVED` freezes during repeated zoom.

### 성능 개선

- Reuse sharp GPU tiles when returning to the same zoom and location within the reader's retention budget.
- Use one application-wide Qt event filter for translation, title bars, and reader input across all windows.
- Skip repeated toolbar translation when Qt creates animations during reader zoom.
- Schedule visible GPU tiles by estimated replay cost, keep the first visible tile responsive, and reuse gradient resources across tiles.
- Publish prepared scenes before saving them to the scratch cache, and give costly scenes more time in the disk and GPU caches.
- Shorten sharp and vector worker polling intervals (`8 ms` / `10 ms`), use `1024px` sharp tiles on pure DX12 pages, and batch up to 4 pure DX12 tiles per compute/copy submission (`leaflet_dx12_page_render_batch_affine`).
- Pre-warm default and per-page ICC color links across all zoom scales before parallel worker lanes start and enlarge vector task batches, eliminating `fz_icc_link` store contention and multi-lane compile slowdowns on dense CMYK/vector PDFs.
- Parallelize CPU tile rasterization (`ReaderRaster`) across up to 4 worker processes (`CPU Worker #0..#3`) instead of serializing one tile at a time on `CPU Worker #0`.

## 1.41.0 - 2026-12-07

### 새 기능

- Add an overprint tab to print preview and an RGB or CMYK proof setting for the CPU renderer.

### 개선

- Click Leaflet next to the tabs to go home while keeping documents open.
- Use distinct thumbnail badge colors for PDF, AI, EPS, and HWPX in Windows Explorer.
- Keep previously generated thumbnails ready to use when scrolling back.
- Mark pages containing matches in yellow on the search thumbnail scrollbar. Offer OCR search when a PDF has no searchable text.
- Start new disk caches at 1 GiB and index the cache schema and eviction order.

### 성능 개선

- Plan nearby page prefetch in Rust and size the background worker pool by CPU availability and RAM.
- Skip distant strokes and glyphs before compiling the high-zoom region.
- Pick the number of GPU scene preparation workers from the work estimated for the first view or the zoomed area.
- Save the worker limit on first launch so subsequent sessions reuse the same ceiling.
- Bypass the document render disk cache when running Leaflet from source.

### 버그 수정

- Restore the renderer and cache options in the Microsoft Store build.

### 기타

- Show the shortest and longest calls in the development function inspector.

## 1.40.4 - 2026-12-05

### 개선

- Label the RAM and disk cache settings by storage type in the renderer menu.
- Turn off the optional CPU preview before the first GPU frame by default.

### 성능 개선

- When panning at the same zoom, render a newly exposed strip in one pass when it fits within the GPU tile budget, reducing repeated blending.
- Let GPU work for newly visible areas take priority over preparing the area outside the screen.

### 기타

- The development function inspector shows one-second samples and cumulative timings on separate tabs.
- The development function inspector shows the current RAM and GPU memory usage of the Leaflet process.

## 1.40.3 - 2026-12-05

### 개선

- Keep file history and reading positions private to the standalone app. The thumbnail panel scrolls with the mouse wheel and has no visible scrollbar.
- PDF thumbnails show a red Leaflet badge. GPU zoom prioritizes visible tiles and applies completed work while panning.
- Open search with Ctrl+F or from the ribbon’s Left Panel menu. Matching page thumbnails show red outlines around the results.

### 성능 개선

- Panning at the same zoom reuses sharp overlapping GPU pixels while newly exposed areas fill in.
- Render search thumbnails at a smaller size and reuse the same CPU worker for the document.
- Reuse GPU scenes from the scratch disk when reopening unchanged PDFs in the reader.
- Prepare a sharper first-page preview off the reader thread and reuse it from the scratch disk.
- Check for an existing text layer in the reader only when OCR runs.
- Render PDF previews and CPU tiles in background workers to keep the interface responsive.
- Prepare GPU tiles at the target zoom level while complex PDFs are still animating.
- Keep the PDF viewport size stable during zoom by reserving space for both scrollbars.
- Display lightweight PDF pages directly on the GPU and use a CPU preview when preparation takes longer.

## 1.40.2 - 2026-12-03

### 성능 개선

- Check for unsaved recovery copies only in the editor to reduce reader startup delays.
- Render sidebar thumbnails for unchanged PDFs in a background process so they do not interrupt scrolling or zooming.
- Reduce repeated work in Windows input and avoid rescanning already translated child widgets when panels are shown again.
- Defer speculative GPU cache maintenance until the visible page is ready.
- Start preparing higher-resolution images for the visible area as soon as zoom settles. When panning at the same zoom, copy overlapping areas of the previous GPU frame in larger blocks.
- Reduce GPU preparation time for grouped artwork by preparing fill geometry only for paths drawn with a solid fill.

### 개선

- Show PDF thumbnails on the Windows desktop and in File Explorer, with a small Leaflet icon in the lower-right corner.
- Let Windows 11 choose from multiple sizes for Store document icons, including the original 256×256 images.

### 버그 수정

- Keep the renderer status current after switching back to GPU rendering following zoom or panning.

## 1.40.1 - 2026-12-02

### 새 기능

- Open HWPX documents in the standard Reader view and save body or table-cell text changes in Editor mode.
- Report pages that could not be rendered on the GPU from the renderer menu.

### 개선

- Use larger Store file-association icons for clearer PDF, AI, EPS and HWPX icons on high-DPI screens.
- Open Annotation Manager automatically for HWPX files containing memos. Edit existing memos or add a memo to selected text in Reader and Editor modes.
- Show a short progress message and a small spinner at the bottom left when opening a document or preparing a newly selected page for GPU rendering.
- Keep the rendering label stable when switching away from a PDF tab.

### 성능 개선

- Save changes to existing HWPX memo text without rebuilding the document preview.
- Keep text and lines sharp while zooming PDFs with GPU rendering, using direct vector drawing on larger pages when recent frames show enough headroom.
- Keep the last GPU frame visible while preparing a new zoom level for PDFs with complex transparency.
- Keep pages on the GPU during zoom and pan after their first GPU frame.
- Reduced GPU copying when zooming in on complex PDFs by reusing the same background for curved edges and transparency masks.
- Draw eligible transparency groups directly on the GPU to reduce repeat drawing when zooming complex PDFs.
- Prepare zoomed pages with complex transparency faster by reducing temporary GPU copies.
- Apply curved clip boundaries directly on the GPU during zoom updates, reducing temporary surfaces.

### 버그 수정

- Locate HWPX memos attached to empty table cells or repeated text.
- Preserve stored line layout for HWPX text when adding memos and show memo pages and attached text in Annotation Manager.
- Fixed white blocks around transparent artwork when zooming in closely on some PDFs.
- Fixed two small windows flashing before the home screen appeared.

## 1.39.6 - 2026-11-30

### 개선

- Remove the reader system tray option so the app exits when its last window closes.

### 성능 개선

- Display zoomed illustrations with overlapping transparency effects faster while preserving their edge colors.

## 1.39.5 - 2026-11-30

### 버그 수정

- Keep dense transparency groups on the GPU instead of rasterizing them on the CPU.

- Keep the GPU preview during wide zoom changes and switch to a complete sharp frame to prevent flashes of white or purple in some PDFs with transparency.

### 성능 개선

- Add opt-in early GPU uploads and geometry group preparation, overlapping resource creation with scene preparation.

- Prepare the default CMYK color conversion while collecting the first page, and warm document-specific transforms before eligible parallel composition.

- Share normalized drawing records and index preceding paint state once per page to reduce GPU preparation work.

- Allow large mixed vector/image pages to prepare independent objects in up to four lanes while limiting retained-record duplication.

- Reuse a shared Rust renderer pool across pages, continuously dispatch object preparation, overlap ordered scene import, and transfer native buffers without copying.

- Share captured page resources between Rust preparation workers and coordinate nearby-page CPU and temporary-memory reservations.

- Show the first preview sooner on large pages and prepare nearby pages while processing paths on the visible page.
- Reduce image and mask pixel copies when preparing GPU scenes.
- Release image buffers earlier to reduce memory use while preparing GPU scenes.
- Compress prepared images and masks, then unpack them as needed for GPU upload to reduce memory use.

## 1.39.3 - 2026-11-20

### 개선

- Click the left panel title to switch between page thumbnails and a compact page list.

### 성능 개선

- Reuse a finished GPU view when returning to a recent zoomed area, preventing a color shift from a temporary CPU frame.
- Keep previously viewed zoomed areas in compressed memory so revisiting them can reuse the prepared drawing data.
- Use less memory during zooming by preparing nearby pages at a lower resolution and releasing temporary GPU tile copies once the page is ready.
- Update the viewport once per zoom step or diagonal scroll input so the reader prepares only the final position.
- Keep zoom and scrolling responsive by reusing prepared previews and applying new GPU scenes after input pauses.
- Avoid preparing another GPU scene when the completed region already covers the screen. Skip sharpening regions left behind after a pan.
- On GPU-supported pages, reuse available GPU previews and display the sharp GPU tiles as they arrive, avoiding an intermediate CPU rendering pass.
- Reduce GPU memory use in gradient-heavy PDFs by sharing identical gradient colors and positions. Gradients with matching geometry can also share a brush.
- Keep useful GPU refinement running while scrolling and display completed tiles at their new positions to reduce blurry updates in complex documents.
- Prepare a wider margin around zoomed viewports and refresh it before scrolling exposes a gap. Reuse partially covered tiles and redraw only newly exposed strips, retaining the existing GPU cache memory limit.

### 버그 수정

- Fix clipped highlights and rings in PDFs that extend radial gradients past their outer edge.
- Preserve the original transparency color space when preparing pages for GPU rendering.
- Use GPU RGB blending for a consistent appearance in supported CMYK transparency effects while zooming.

## 1.39.2 - 2026-11-17

### 개선

- Show first-page PDF preview cards on the home screen, with columns adapting to window width. Stack Favorites and Recent in one scroll area; show up to two favorite rows (one on short windows) with an expansion button. Keep the latest 30 recent files.
- Reuse home thumbnails across launches within the shared disk-cache budget. Scene-cache Off still retains up to 16 MB of thumbnails. Remove thumbnails when files leave both Recent and Favorites; prepare visible previews outside the GUI process with bounded RAM.
- Label GPU scenes containing ordinary images or masks as GPU rendering. Reserve CPU+GPU rendering for actual CPU-rasterized regions, and clarify GPU image drawing, color conversion, and mask composition in the responsibility tooltip.

### 성능 개선

- Restore saved home thumbnails together without launching the PDF engine, reducing delayed, sequential card updates after restarting.
- Use GPU preparation for supported ICC/CMYK image color conversion and alpha masks. Render independent vector patterns with a retained GPU pattern instead of duplicating cell commands. Keep bounded decoding and regional fallbacks.
- Keep eligible JPEG images, including small previews, compressed through page preparation and caching, and use GPU-assisted YCbCr display. Reuse native-resolution scenes across zoom levels without preparing them again.
- Prepare up to four nearby vector pages concurrently with short-lived native workers. Cache completed scenes in RAM, prioritize the visible page, and limit ongoing work by available memory.

### 기타

- Add `run_cpu.py` for local comparisons. Open a fresh Reader process using CPU rendering without changing saved renderer preferences or joining the resident tray process.

## 1.39.1 - 2026-11-08

### 개선

- Increase recent-file history from 10 to 50 entries on the home screen and in the Recent Files menu.

### 성능 개선

- Plan mask backdrop inputs only at scope closure, avoiding simultaneous reservation across nested masks and reducing unused temporary GPU storage.
- Reduce repeated GPU preparation and transparency-effect setup while zooming and panning complex pages. Skip larger off-screen vector ranges during sharp rendering. Release idle pixel buffers and scene resources when no longer needed.

## 1.39.0 - 2026-11-06

### 새 기능

- Offer include/exclude document choices directly under View → Dark mode. Document colors follow the app theme and the ribbon moon remembers inclusion. Darken bright paper and lighten text while preserving pictures and already-dark areas when possible, without changing the PDF file.

### 개선

- Prepare nearby vector pages according to scene sizes and available memory, without fixed page-count limits. Keep recent scenes ready and archive displaced scenes with background LZ4 compression in RAM, restoring them without disk access or PDF recompilation. Clear stale scenes on edits, close and memory pressure.
- Right-click the moon to choose document inclusion. Remove accidental command-bar hiding from the default context menu; toggle the command bar with its checkbox in View.
- Add an icon-only Dark mode button to the reader and editor ribbon. Switch immediately between light, dark and Windows appearance, and remember the choice.
- Put the editor's magic wand on the reader ribbon and remove its back/forward navigation buttons.
- Keep custom title bars, document tabs and window controls readable in light and dark mode.
- Switch between Reader and Editor from the home screen; close the empty previous home only after the other workspace is ready.
- Center the ribbon moon without a split arrow and move appearance options to View → Dark mode, with menu labels shown in full on the home screen and in documents.

## 1.38.0 - 2026-11-05

### 새 기능

- Copy selected text or the current page in AI-assisted reading order (Ctrl+Shift+C). Analysis runs locally and releases its model memory when finished.

### 개선

- Switch CPU/GPU display immediately from the View menu, preserving the current document, zoom, reading position and unsaved changes.
- Add display renderer selection and a vector page cache limit to the View menu. Retain recently viewed GPU drawing resources and prepare nearby pages without creating page-image caches.
- Show Reader or Editor mode clearly on the home screen.
- Reduce redundant opacity composition for single gradients in complex illustrations.
- Reduce blur after zooming complex posters by preparing sharp GPU tiles immediately. Keep small knockout illustrations on the GPU when their command count is low.
- Allow larger GPU pages with a higher, bounded memory budget. Prevent unusually complex glyphs, deeply nested patterns, empty gradients and very wide images from unnecessarily switching the entire page to CPU display.
- Draw more transparency, patterned fills, mesh gradients, Type3 glyphs and dashed hairlines on the GPU, reducing CPU bitmap preparation while zooming. CMYK transparency uses an RGB approximation; CPU mode retains the reference appearance.
- Follow Windows light/dark mode for the interface, title bars and icons while keeping PDF colors unchanged.
- Use Leaflet consistently in documentation titles and product guidance while retaining internal compatibility identifiers.
- Keep the editor entry in the Edit menu and Ctrl+E shortcut, simplifying the reader toolbar.

- Render simple Type3 vector fonts directly on the GPU, keeping text sharper while zooming and reducing high-zoom memory use.

- Reduce installation size by excluding an unused software graphics library.

- Reduce OCR package size by rendering PDF pages in an isolated helper using the main application runtime.

- Update the PDF engine, image processing, OCR and packaging libraries.

### 버그 수정

- Avoid rendering complex illustrations twice after zooming while higher-resolution images are still being prepared.
- Fix release packaging tests on Windows accounts with short temporary-directory paths.
- Include exact-version source directions for the PDF engine's compatibility packages when preparing release files.
- Keep Reader and Editor shortcuts distinct in the Windows Start menu. Create desktop shortcuts as a pair and provide separate Reader/Editor entry points in Store packages.
- Fix installed OCR failing to initialize because of an outdated bundled runtime.
- Preserve required Python SSL runtime data so installed OCR can download its models.

## 1.37.5 - 2026-11-03

### 개선

- Simplify the rendering status tooltip to show only the work handled by the CPU and GPU.

### 기타

- Organize repository tools and detailed documentation by purpose, and simplify the English and Korean landing pages.

## 1.37.4 - 2026-11-02

### 개선

- Raise the document zoom limit to 3200%, including percentage input and saved reading positions, while keeping high-zoom rendering memory bounded.

### 성능 개선

- Keep the document view responsive while receiving prepared GPU pages, and reduce temporary pixel memory when displaying CPU-rendered tiles.

### 버그 수정

- Fix two-finger touchpad scrolling losing diagonal movement in document and artboard views, and prevent diagonal movement at page edges from turning pages unexpectedly.

## 1.37.3 - 2026-11-01

### 성능 개선

- Prepare complex PDF pages faster when opening documents and switching pages.
- Reduce memory use when viewing PDFs, including page previews and thumbnails.
- Reduce waiting when returning to previously opened PDFs.

Some illustrations may show slight differences in colors or edges. Use CPU mode when you need to check the exact appearance.

### 버그 수정

- Fix GPU-rendered pages containing ordinary images being incorrectly labeled CPU+GPU.
- Fix GPU display falling back to CPU when a development launch uses another Python environment's PDF libraries.
- Preserve the reason for switching to CPU display when GPU preparation fails.
- Make development launches through `run.pyw` open a fresh process and exit on close without reusing or remaining in the system tray.

## 1.37.2 - 2026-10-28

### 개선

- Use a dedicated left-sidebar icon for the panel button so its purpose stays clear, including when the panel is hidden.

## 1.37.1 - 2026-10-26

### 개선

- Pan the reader and editor document views horizontally and vertically by holding the middle mouse button and dragging, while keeping the selected tool and existing selection.
- Exclude files in temporary folders, including Outlook attachment caches, from Recent Files and filter existing temporary entries from the home page and menu.
- Name the main Start menu and desktop shortcuts simply Leaflet.

### 성능 개선

- Keep high-zoom GPU image storage bounded by preparing only the visible image regions and up to one screen of margin on each side. Text and paths remain vector; approaching the prepared boundary starts replacement early, with a bounded area on large displays.
- Release intermediate color/mask images as each alpha scope is combined during extraction, lowering preparation memory and keeping more source densities within the existing GPU image budget.
- Fold compatible raster alpha masks into their color images, reducing GPU composition and image storage. Keep sharp masks with different sampling rules separate; filtered edges may differ slightly.
- Reduce UI preparation work and duplicate scene storage during exact GPU updates.
- Prepare worker resources only for commands selected by visible tiles, reducing unnecessary preparation on zoomed pages.
- Plan temporary GPU surface lifetimes per tile and allocate bounded texture-array storage in batches, reducing repeated allocation during exact composition.
- Compile small, complex isolated illustrations into bounded transparent images before expanding their geometry, reducing GPU scene preparation and drawing work. Keep surrounding text and clipping as vectors; illustration colors and edges may differ from CPU mode.

## 1.37.0 - 2026-10-21

### 새 기능

- Manage document annotations in a separate window: search notes, highlighted text and authors, filter by type, navigate to their locations, edit comments and delete annotations. Keep saving and undo/redo connected to the original document.
- Add magnetic image/object placement against page and peer edges/centers, with visible alignment guides and a toolbar/property toggle. Hold Ctrl to move freely while retaining guides; keep Shift axis locking and single-step undo.

### 성능 개선

- Improve GPU rendering of complex PDF pages by reducing intermediate transparency, clipping and mask composition work. Keep text and vectors at full display resolution; antialiased effect edges may differ slightly.
- Reduce GPU scene preparation overhead and memory use on complex pages.

### 개선

- Close the left thumbnail/bookmark panel directly with its header's X button.

## 1.36.0 - 2026-10-15

### 새 기능

- Add an editor artboard overview with multiple PDF pages on one canvas, zooming, panning and view-only page arrangement. Double-click a page to return to precise editing; keep PDF coordinates and page order unchanged.

### 개선

- Enable highlights and notes in reader mode, with Save writing them into the original PDF and Save As creating a PDF copy. Preserve annotation undo/redo and prompt before closing or switching to the editor with unsaved changes.

### 버그 수정

- Add an Illustrator-compatible PDF save checkbox, enabled by default, to remove outdated Illustrator editing data and prevent old pages or content from returning. Uncheck it to preserve existing Illustrator data; original AI layer/effect editing is not reproduced.

## 1.35.1 - 2026-10-09

### 성능 개선

- Improve zoom responsiveness on complex GPU-rendered pages and progressively restore sharp detail after zooming stops.
- Reuse rendered results across zoom levels and pans, adjusting the GPU cache to available memory to reduce repeated rendering.

### 기타

- Recommend Microsoft Store for the stable version in both READMEs.

## 1.35.0 - 2026-10-08

### 개선

- Choose whether to remove document metadata and Leaflet object re-editing information when saving as PDF. Both options are off by default and preserve visible content.
- Bundle source, dependency-source directions and checksums into one release-files ZIP, and stop creating sPDF-named installer and executable aliases.
- Select existing images placed directly on PDF pages to move, resize, or delete them, with undo and redo. Images inside groups or clipping scopes are excluded.
- Click an image or editable object in the editor to select it automatically; text clicks continue to edit or select text.
- Highlight editable objects on hover and resize selections with eight handles, image aspect locking and Shift-constrained movement. Organize position and size controls in the right properties panel.
- Delete selected objects with Delete, move them with arrow keys, cancel or clear selections with Esc, and hold Space to pan temporarily while keeping the editing state.

### 성능 개선

- Open files faster when the reader is resident by forwarding launches before GUI initialization and reducing repeated interface translation during tab creation.
- Reduce installer and MSIX size by omitting unused video libraries, AVIF codecs, Qt web-display components and unused Qt translations while preserving GPU rendering, supported image imports and OCR process isolation.

## 1.34.8 - 2026-10-07

### 개선

- Select multiple files in the Open dialog and open each in its own tab, reusing existing tabs for already-open files.

### 버그 수정

- Ask before removing files that cannot be opened from Recent Files and Favorites, without deleting the original file.
- Refresh the entire window, including the title bar and child surfaces, after monitor scaling changes and window dragging ends.

## 1.34.7 - 2026-10-06

### 새 기능

- Reopen closed documents with Ctrl+Shift+T, restoring their page and zoom.
- Move a tab to a new window from its context menu while preserving edits.
- Drag tabs out into new windows or into another window's tab strip, with insertion markers and Escape cancellation.

### 버그 수정

- Remove temporary backups after successful saves and automatically remove Windows save-lock files when saving ends.
- Fix false text-box overflow errors when replacing text that fits the original line box.
- Preserve original fonts, sizes and positions when editing a fragment within mixed-format text, such as a date or number.
- Fix failures when starting the editor workspace.
- Refresh window layout and native rendering surfaces after display scaling changes, without changing document zoom.
- Keep nested blends inside non-isolated Normal transparency groups on the GPU, and prepare luminosity masks before the first GPU frame.

## 1.34.5 - 2026-09-30

### 버그 수정

- Keep filled text without font outlines on the GPU by rendering the original text to transparent images and refreshing their resolution when zooming.

## 1.34.4 - 2026-09-29

### 버그 수정

- Keep pages with empty font glyphs on the GPU, preserving empty text clipping and visible text.

## 1.34.3 - 2026-09-29

### 성능 개선

- Prepare nearby pages in the direction of travel and pause background work when the current page or available memory needs priority.
- Reuse prepared vector scenes across zoom changes while refining image resolution separately.

## 1.34.2 - 2026-09-29

### 성능 개선

- Adjust rendering caches to available RAM and GPU memory, and prepare nearby pages in a low-priority background process while idle.
- Reuse GPU-rendered complex pages at the same scale to reduce repeated mask and transparency processing while scrolling. Very large or rotated pages retain direct rendering.
- Refresh the title bar and tab strip after the first document layout settles.

## 1.34.1 - 2026-09-28

### 개선

- Render more overlapping transparency and masked images on the GPU instead of rasterizing their regions on the CPU.
- Fix missing artwork in nested GPU transparency groups.

## 1.34.0 - 2026-09-27

### 새 기능

- Open EPS files with an installed Ghostscript interpreter. Save edited results as PDF while preserving the EPS source.
- Ghostscript is not bundled. Install it separately to use EPS files.

### 개선

- Smooth enlarged photos and bitmap images on the GPU to reduce blocky pixels.
- Remove unnecessary pixel copies before GPU upload, redundant RGBA buffers for opaque images, and repeated hashing of shared image pixels.
- Distinguish PDF, AI and EPS file icons with extension badges and separate colors.

## 1.33.12 - 2026-09-27

### 개선

- Replace app and installer icons with a paper-and-leaf Leaflet mark and match the PDF file icon color.

## 1.33.11 - 2026-09-26

### Bug fixes

- Make GitHub release URL validation tolerant of harmless API URL formatting differences.

English | [한국어](CHANGELOG.ko.md)

## 1.33.10 - 2026-09-26

### 성능 개선

- Start uncached GPU scene preparation in a separate process after the first preview has been painted.
- Reuse prepared scenes immediately in automatic and GPU modes, and persist worker results in the background.

## 1.33.9 - 2026-09-26

### 성능 개선

- Calculate whole-file GPU cache hashes in the background without blocking rendering or GPU preparation.
- Defer cache writes until hashing completes and cancel pending work when a document changes or closes.

## 1.33.8 - 2026-09-24

### 성능 개선

- Reuse immutable document snapshots during GPU preparation to avoid copying and recompressing large pages.
- Open worker input directly from disk to reduce temporary memory use.
- Export current pages separately for edited or encrypted documents to preserve rendering and isolation.

## 1.33.7 - 2026-09-24

### 개선

- Use Leaflet names for installers, executables, MSIX packages, and source release files.
- Preserve automatic updates from older versions and existing user settings.

## 1.33.6 - 2026-09-23

### Bug fixes

- Reserve space for the initial vertical scrollbar before rendering so fit-width zoom is accurate without drawing the page twice.

## 1.33.5 - 2026-09-23

### Bug fixes

- Recalculate fit-width zoom after the first render if a vertical scrollbar narrows the document viewport.

## 1.33.4 - 2026-09-23

### Improvements

- Add a small app icon beside Leaflet in the reader and editor title bars.
