# 개발 안내 / Development

명령은 저장소 루트에서 실행하며, 의존성이 설치된 Python 환경을 사용합니다.
Run these commands from the repository root with the prepared Python environment.

| 작업 / Task | 명령 / Command |
| --- | --- |
| 개발 실행 / Launch | `python run.py` |
| 함수 검사기 / Function inspector | `python run.py --profile` 또는 `python run_profile.pyw` |
| 전체 검사 / Full tests | `python -m tools.ci.run_tests` |
| 특정 검사 / Selected tests | `python -m tools.ci.run_tests --only test_release_packaging` |
| 실행 파일 / Executables | `tools\build\build_exe.bat` |
| 데스크톱 셸 빌드 / Desktop shell | `native\build_qt_shell.bat` |
| DX12 타일 빌드 / DX12 tiles | `native\build_dx12_tiles.bat` |
| 설치 파일 / Installer | `tools\build\build_installer.bat` |
| MSIX 준비 / MSIX | [MSIX 안내](MSIX.md) |

실행 파일을 먼저 빌드한 뒤 설치 파일을 만듭니다. 결과물은 기존과 같이 `dist/`와 `Output/`에 생성됩니다.
Build executables before the installer. Outputs remain in `dist/` and `Output/`.

- [소스·의존성·빌드 환경 / Source and build requirements](SOURCE_CODE.md)
- [개발 런처와 실행 환경](RUNTIME.ko.md) / [Development runtime](RUNTIME.md)
- [도구 목록 / Tool reference](../../tools/README.md)
- [기여 시 저장소 규칙 / Repository rules](../../AGENTS.md)

- [라이브러리 업데이트 / Dependency updates](DEPENDENCIES.md)

## 개발 검증과 배포 / Validation and release

- 함수 검사기는 실시간 1초 구간과 검사기 시작 후 누적 시간을 분리합니다. 본체와 별도 워커 프로세스의 RSS를 표시하며, 활성 Direct2D 하드웨어 화면의 GPU 메모리도 표시합니다. 한 GPU 장면 프로세스 안의 스레드는 그 프로세스의 RAM을 공유합니다.
- CI는 Windows에서 내장 창·문서 워크플로 테스트를 각각 별도 프로세스로 실행합니다. 실패를 수정한 뒤에는 로그 마지막의 `--only` 명령으로 실패한 항목만 다시 실행합니다. 테스트 프로세스가 결과를 쓰기 전에 종료되면 해당 프로세스에 묶인 검사만 다시 실행합니다. `tools.ci.run_tests`는 `--strict-native` 및 C++ `ui_runtime` 실구동 테스트로 순수 네이티브 구성을 검증하며, 레거시 PyQt5 GUI/테스트는 `v1.45.1`에서 제거되었습니다. 성능 측정 스크립트는 `tools/benchmarks/`에 있습니다.
- GitHub 배포는 버전 태그에서 전체 테스트 통과 후 Windows 설치 파일과 소스·체크섬 묶음을 게시합니다. Microsoft Store용 MSIX는 별도로 준비합니다.

The development inspector shows one-second and cumulative timings, resident RAM for the application and worker processes, and GPU memory on an active hardware Direct2D view. GitHub builds the Windows installer and matching source bundle after the tagged tests pass. Store packaging follows the [MSIX procedure](MSIX.md).

### 네이티브 렌더러 개발 / Native renderer builds

`tools\build\build_exe.bat`은 `.venv\Scripts\python.exe` 환경에서 PyInstaller 없이 순수 네이티브 Qt 6 + Rust + C++ 배포본(`dist\Leaflet`)을 생성합니다. 데스크톱 셸(`native/qt_shell/`)을 수정했다면 `native\build_qt_shell.bat`로 빌드·배포합니다(`native/bin/qt_shell/leaflet-qt.exe`, 미사용 `dxcompiler.dll`·`dxil.dll` 자동 제외). DX12 타일 렌더러는 `native\build_dx12_tiles.bat`, Direct2D 소스는 `native\build_d2d_renderer.bat`로 다시 빌드합니다. Rust 코드 또는 MuPDF SDK를 바꿨다면 같은 Python 환경에서 `python native/build_path_packer.py`와 `python native/build_mupdf_path.py`를 실행한 뒤 개발본을 확인합니다.

Run the Direct2D build script after editing its C++ sources. Rebuild the Rust worker and native MuPDF adapter in the same Python environment when changing the scene compiler or MuPDF SDK. Use `python -m tools.ci.run_tests --single tests.test_d2d_backend` to check the native renderer.

리더 프리페치 정책과 영역 장면 계획은 각각 `native/path_packer/src/reader_prefetch.rs`, `scene_compiler/native_input.rs`에 있습니다. Rust 변경 후 `python native/build_path_packer.py`로 Python 확장과 실행 워커를 함께 갱신하고 `python -m tools.ci.run_tests --single tests.test_reader_view`로 페이지 이동·메모리 제한·워커 승격을 확인합니다. [벤치마크 조건과 결과](../benchmarks/README.md)

영역 준비를 비교할 때 `MUPDF_MT=0`은 워커 내부 병렬 준비를 끕니다. `LEAFLET_SCENE_PREP_ORDER=layer`는 예약된 앞쪽 작업 중 무거운 작업을 우선 착수하는 실험을 켭니다. `LEAFLET_SCENE_PREP_STATS=1`은 워커 수, 준비 시간, 완료한 결과가 PDF 순서대로 조립되기까지 기다린 시간을 출력합니다.

독립 실행판의 워커 상한은 첫 실행에 사용자 로컬 데이터의 `render-worker-limit` 파일에 저장합니다. 개발 비교에 `LEAFLET_PREPARE_WORKERS`를 지정하면 그 실행에서 Rust 장면 워커 상한을 따로 확인할 수 있습니다. 기존 저장값을 변경하지 않습니다.
