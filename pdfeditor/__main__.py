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

    import argparse
    from . import settings
    parser = argparse.ArgumentParser(prog="Leaflet")
    parser.add_argument("path", nargs="?")
    parser.add_argument("--workspace", choices=("reader", "editor"))
    parser.add_argument("--peer")
    parser.add_argument("--peer-token")
    parser.add_argument("--peer-request")
    parser.add_argument("--no-updates", action="store_true")
    renderer = parser.add_mutually_exclusive_group()
    renderer.add_argument("--dx12-only", action="store_true")
    renderer.add_argument("--d2d-only", action="store_true")
    if not getattr(sys, "frozen", False):
        parser.add_argument("--adaptive-lod", action="store_true",
                            help="Test DX12 subpixel culling during motion")
    parser.add_argument("--no-resident", action="store_true",
                        help="Open a fresh process and exit when its last window closes")
    if development and not getattr(sys, "frozen", False):
        parser.add_argument("--profile", action="store_true", help="Show development function timings")
        parser.add_argument("--prefer-dx12", action="store_true", help="Prefer DX12 for supported sharp tile passes")
    args = parser.parse_args()
    if getattr(args, "adaptive_lod", False) and not args.d2d_only:
        import os
        os.environ["LEAFLET_ADAPTIVE_LOD"] = "1"
        allow_residency = False
    if args.dx12_only or args.d2d_only:
        import os
        enabled = "1" if args.dx12_only else "0"
        os.environ.update(LEAFLET_DX12_TILES=enabled,
                          LEAFLET_DX12_PRESENT=enabled, LEAFLET_DX12_COLOR_IMPORT=enabled,
                          LEAFLET_D3D11ON12=enabled, LEAFLET_RENDER_BACKEND="gpu")
        allow_residency = False
    if getattr(args, "prefer_dx12", False) and not args.d2d_only:
        import os
        os.environ["LEAFLET_DX12_TILES"] = "prefer"
        os.environ.setdefault("LEAFLET_DX12_EXPERIMENTAL_PAINT", "1")
    from .paths import is_packaged
    # MSIX updates are installed through the package channel, not Inno Setup.
    args.no_updates = args.no_updates or is_packaged()
    settings.initialize_render_worker_limit()
    from .windows_integration import packaged_workspace
    workspace = args.workspace or packaged_workspace() or settings.startup_workspace()
    set_current_process_app_id(workspace)

    from PyQt5.QtCore import Qt
    from PyQt5.QtGui import QIcon
    from PyQt5.QtWidgets import QApplication

    from .meta import APP_NAME, APP_VERSION
    from .paths import app_icon
    from .theme import apply_fluent_theme

    # Windows의 모든 Qt 대화상자 제목 표시줄에 자동으로 붙는 `?`
    # 컨텍스트 도움말 버튼을 앱 전체에서 제거한다.
    QApplication.setAttribute(Qt.AA_DisableWindowContextHelpButton, True)
    QApplication.setAttribute(Qt.AA_EnableHighDpiScaling, True)
    QApplication.setAttribute(Qt.AA_UseHighDpiPixmaps, True)
    # Preserve Windows fractional scales (125%, 150%, 175%) instead of
    # rounding them to an integer device pixel ratio.
    QApplication.setHighDpiScaleFactorRoundingPolicy(
        Qt.HighDpiScaleFactorRoundingPolicy.PassThrough)
    # Reader tabs can move between top-level windows without recreating GL
    # contexts. Embedded hosts retain full control of their own QApplication.
    QApplication.setAttribute(Qt.AA_ShareOpenGLContexts, True)
    app = QApplication(sys.argv)
    try:
        from ._path_packer import gpu_start_direct_storage_probe
        gpu_start_direct_storage_probe()
    except (ImportError, AttributeError):
        from .d2d_backend import start_direct_storage_probe
        start_direct_storage_probe()
    from .app import new_window
    app.setApplicationName(APP_NAME)
    app.setApplicationVersion(APP_VERSION)
    app.setOrganizationName(APP_NAME)
    from .i18n import install as install_i18n
    install_i18n(app)
    apply_fluent_theme(app)
    from .gpu_recovery import install as install_gpu_recovery
    install_gpu_recovery(app)
    from .recovery_ui import application_recovery_store
    try:
        application_recovery_store()
    except OSError:
        from PyQt5.QtWidgets import QMessageBox
        from .i18n import localize
        QMessageBox.warning(None, APP_NAME, localize('The recovery folder is not writable. Save your work manually.', context='__main__'))
    import os
    icon = app_icon()
    if os.path.exists(icon):
        app.setWindowIcon(QIcon(icon))

    # 공식 실행 진입점에서만 자체 업데이트를 켠다. 다른 프로그램이
    # pdfeditor를 내부 모듈로 불러 new_window/AppWindow를 만들면 기본값은 꺼짐이다.
    if not args.no_updates and not args.peer and getattr(sys, "frozen", False):
        from pathlib import Path
        from .meta import APP_VERSION
        from .paths import user_data_dir
        from .background_update import clean_staging
        try:
            marker = Path(user_data_dir()) / "update-retry"
            if marker.is_file():
                if marker.read_text(encoding="ascii") == APP_VERSION:
                    settings.mark_automatic_update_check(now=0)
                marker.unlink()
            clean_staging(APP_VERSION)
        except (OSError, ValueError):
            pass
    window = new_window(args.path, updates_enabled=not args.no_updates,
                        workspace_mode=workspace, standalone=True)
    if not args.no_updates and not args.peer and not getattr(args, "profile", False):
        from .update_session import restore
        restore(window)
    if getattr(args, "profile", False):
        if sys.platform == "win32":
            from .dev_profile_process import ProfileHost
            inspector = ProfileHost(window)
            app.aboutToQuit.connect(inspector.shutdown)
        else:
            from .dev_function_inspector import FunctionInspector
            inspector = FunctionInspector(window)
            app.aboutToQuit.connect(inspector.stop_capture)
            inspector.show()
    from .process_workspace import application_bridge
    bridge = application_bridge()
    if args.peer and args.peer_token:
        bridge.connect_parent(args.peer, args.peer_token, args.peer_request)
    # Dispose the reader while the Qt event loop can still process deferred deletes.
    app.aboutToQuit.connect(window.deleteLater)
    sys.exit(app.exec_())


if __name__ == "__main__":
    main()
