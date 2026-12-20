import sys


def main(*, allow_residency=True, development=False):
    if sys.argv[1:] == ["--session-worker"]:
        from .session_worker import main as session_main
        sys.exit(session_main())

    if "--home-preview-worker" in sys.argv:
        from .home_preview_worker import main as preview_main
        index = sys.argv.index("--home-preview-worker")
        sys.exit(preview_main(sys.argv[index + 1:]))

    if "--pdf-layout-worker" in sys.argv:
        from .layout_worker import main as layout_main
        index = sys.argv.index("--pdf-layout-worker")
        sys.exit(layout_main(sys.argv[index + 1:]))

    if "--pdf-raster-worker" in sys.argv:
        from .pdf_raster_worker import main as raster_main
        sys.exit(raster_main())

    if "--gpu-scene-worker" in sys.argv:
        from .gpu_scene_worker import main as gpu_scene_main
        index = sys.argv.index("--gpu-scene-worker")
        sys.exit(gpu_scene_main(sys.argv[index + 1:]))

    # Set each workspace's shell identity before creating any GUI windows.
    from .windows_integration import set_current_process_app_id

    # OCR은 별도 실행 파일(leaflet-ocr.exe)이 처리한다 — 같은 프로세스에서
    # Qt와 onnxruntime를 함께 로드하면 DLL 초기화가 깨지기 때문(paths.py).
    # 개발 모드에서 `--ocr-worker`로 직접 호출하는 경우만 지원(테스트용).
    if "--ocr-worker" in sys.argv:
        set_current_process_app_id()
        from .ocr_subprocess import main as ocr_main
        sys.exit(ocr_main())

    from pathlib import Path
    from .dev_startup import maybe_launch_native_qt
    maybe_launch_native_qt(Path(__file__).resolve().parents[1] / "module.py", default=True)


if __name__ == "__main__":
    main()
