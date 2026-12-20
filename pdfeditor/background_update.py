"""Install verified GitHub releases on the last normal window close."""
import ctypes
import hashlib
import os
from pathlib import Path
import shutil
import time
import subprocess
import sys
import tempfile
from threading import Event, Thread

from PyQt5.QtCore import QObject, pyqtSignal

from .paths import is_packaged, user_data_dir
from .update_service import GitHubUpdateService, UpdateError, version_tuple


def installation_scope():
    if sys.platform != "win32" or not getattr(sys, "frozen", False) or is_packaged():
        return None
    import winreg
    key = (r"Software\Microsoft\Windows\CurrentVersion\Uninstall"
           r"\{7C2F9A4E-3B71-4E0C-9D2A-5F6B1A8C0E11}_is1")
    exe = Path(sys.executable).resolve()
    for hive, scope in ((winreg.HKEY_CURRENT_USER, "/CURRENTUSER"),
                        (winreg.HKEY_LOCAL_MACHINE, "/ALLUSERS")):
        try:
            with winreg.OpenKey(hive, key, 0, winreg.KEY_READ | winreg.KEY_WOW64_64KEY) as handle:
                location = winreg.QueryValueEx(handle, "InstallLocation")[0]
            if location and (Path(location) / "Leaflet.exe").resolve() == exe:
                return scope
        except OSError:
            continue
    return None


def install(path, update, language, scope):
    asset = update.asset
    if not scope or scope != installation_scope() or path.name != asset.name:
        raise UpdateError("Installation changed")
    with path.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != asset.sha256:
            raise UpdateError("Invalid installer digest")
        args = [scope, "/VERYSILENT", "/SUPPRESSMSGBOXES", "/SP-", "/NORESTART",
                "/NOCLOSEAPPLICATIONS", "/NORESTARTAPPLICATIONS",
                "/LANG=" + ("korean" if language == "ko" else "english"),
                "/LEAFLETPID=" + str(os.getpid()), "/LOG=" + str(path.parent / "install.log")]
        if scope == "/ALLUSERS":
            launch = ctypes.windll.shell32.ShellExecuteW
            launch.restype = ctypes.c_ssize_t
            if launch(None, "runas", str(path), subprocess.list2cmdline(args), str(path.parent), 1) <= 32:
                raise UpdateError("Administrator approval was not granted")
        else:
            subprocess.Popen([str(path), *args], cwd=path.parent, close_fds=True)


def clean_staging(current):
    """Remove only completed or abandoned Leaflet installer downloads."""
    root = Path(user_data_dir()) / "installer-cache"
    if not root.is_dir():
        return
    for folder in root.glob("update-*"):
        try:
            if not folder.is_dir() or folder.is_symlink() or folder.resolve().parent != root.resolve():
                continue
            for path in folder.glob("Leaflet_Setup_*.exe*"):
                name = path.name.removesuffix(".part")
                if not name.endswith(".exe"):
                    continue
                version = version_tuple(name[len("Leaflet_Setup_"):-4])
                if version <= version_tuple(current) or time.time() - path.stat().st_mtime > 7 * 86400:
                    path.unlink()
            if not any(folder.glob("*.exe*")) and time.time() - folder.stat().st_mtime > 3600:
                (folder / "install.log").unlink(missing_ok=True)
                folder.rmdir()
        except (OSError, UpdateError):
            continue


class BackgroundUpdate(QObject):
    finished = pyqtSignal(object)

    def __init__(self, application):
        super().__init__(application)
        self.cancel = Event()
        self.busy = False
        self.ready = None
        self.finished.connect(self._finished)
        application.aboutToQuit.connect(self.cancel.set)

    def start(self, service, update, scope):
        if self.busy or not scope or not update.asset or not update.asset.sha256:
            return False
        if version_tuple(update.version) <= version_tuple(service.current_version):
            return False
        if self.ready and version_tuple(self.ready[1].version) >= version_tuple(update.version):
            return True
        self.busy = True
        # Until a newer binary is actually running, allow an interrupted
        # download or rejected UAC prompt to be retried on the next launch.
        self.retry_marker = Path(user_data_dir()) / "update-retry"
        try:
            self.retry_marker.write_text(service.current_version, encoding="ascii")
        except OSError:
            pass

        def download():
            folder = None
            result = None
            try:
                root = Path(user_data_dir()) / "installer-cache"
                root.mkdir(parents=True, exist_ok=True)
                folder = Path(tempfile.mkdtemp(prefix="update-", dir=root))
                client = GitHubUpdateService(service.current_version, download_root=folder,
                                             language=service.language)
                path = client.download(update, cancel=self.cancel)
                result = (path, update, service.language, scope)
            except Exception:
                if folder:
                    shutil.rmtree(folder, ignore_errors=True)
            if not self.cancel.is_set():
                self.finished.emit(result)

        Thread(target=download, name="Leaflet update download", daemon=True).start()
        return True

    def _finished(self, result):
        self.busy = False
        if result:
            if self.ready:
                shutil.rmtree(self.ready[0].parent, ignore_errors=True)
            self.ready = result

    def on_close(self, window):
        if not self.ready or self.busy:
            return False
        from .update_session import capture
        folder = None
        try:
            folder = capture([window], window)
            gpu_session = getattr(self.parent(), "_gpu_session", None)
            if gpu_session is not None:
                gpu_session.close()
            install(*self.ready)
        except Exception:
            if folder:
                shutil.rmtree(folder, ignore_errors=True)
            return False
        self.ready = None
        return True
