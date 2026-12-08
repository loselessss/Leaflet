# 개발 실행 환경


Python, PyQt5, PyMuPDF, Direct2D, RapidOCR로 개발했습니다.

`run.py`와 `run.pyw`는 저장소의 `.venv`가 있으면 먼저 해당 Python으로 전환합니다.
Windows 기본 Python과 네이티브 렌더러의 MuPDF 버전이 달라지는 것을 방지합니다.
`.venv`가 없는 소스 환경에서는 직접 선택한 Python과 같은 SDK로 네이티브 모듈을 빌드해야 합니다.
설치본과 다른 프로그램의 내부 모듈 실행에는 이 개발 런처 전환이 적용되지 않습니다.

`run.py`는 콘솔과 함께, `run.pyw`는 콘솔 없이 개발본을 엽니다. 마지막 창을 닫으면 종료합니다. 함수 검사기를 함께 열려면 `python run.py --profile` 또는 `python run_profile.pyw`를 사용합니다.

`app.py`를 사용하는 소스 실행에서는 문서의 GPU 장면과 첫 화면 미리보기 디스크 캐시를 건너뜁니다. RAM 장면과 홈 썸네일은 재사용합니다. 설치본의 디스크 캐시 설정은 설치본에서 관리합니다.

소스에서 실행하기 전에 `python native/build_path_packer.py`로 Rust 확장 모듈을 빌드합니다. 리더는 CPU·GPU 모드 모두에서 이 모듈로 화면 좌표를 계산합니다. 리더 뷰, 프리페치, 장면 컴파일러를 수정하면 다시 빌드합니다. 페이지 이동 지연의 원인을 좁힐 때는 해당 실행에 `LEAFLET_SCENE_PREFETCH=0`을 지정해 주변 페이지 준비를 끌 수 있습니다.

[소스·빌드 안내](../../SOURCE_CODE.md),
[리더 API 연동](../architecture/READER_INTEGRATION.md),
[Windows 렌더러](../architecture/WINDOWS_RENDERING_BACKEND.md),
[MSIX 패키징](MSIX.md)을 참고하세요.
