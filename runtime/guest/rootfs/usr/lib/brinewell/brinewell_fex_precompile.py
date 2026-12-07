"""Best-effort, incremental FEX static-code-cache preparation for game launches."""
import concurrent.futures
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import time
import uuid

NON_BINARY_SUFFIXES = frozenset((
    ".py", ".pyc", ".pyo", ".pyi", ".pxd", ".pyx",
    ".txt", ".md", ".rst", ".json", ".xml", ".ini", ".cfg", ".conf",
    ".yaml", ".yml", ".toml", ".csv", ".tsv", ".log",
    ".html", ".htm", ".css", ".js", ".mjs", ".cjs", ".map",
    ".h", ".hpp", ".hxx", ".hh", ".c", ".cc", ".cpp", ".cxx", ".inc",
    ".pc", ".la", ".a", ".cmake", ".in", ".am", ".ac", ".m4",
    ".lua", ".sh", ".bash", ".zsh", ".bat", ".cmd", ".ps1",
    ".hlsl", ".glsl", ".cso", ".spv", ".dxbc", ".dxil",
    ".pdb", ".dmp", ".def", ".idl", ".rc", ".manifest",
    ".mo", ".po", ".pot", ".qm", ".ts",
    ".pem", ".crt", ".cer", ".key", ".pub", ".sig", ".cat",
    ".ttf", ".otf", ".ttc", ".woff", ".woff2", ".eot", ".fnt",
    ".png", ".jpg", ".jpeg", ".gif", ".bmp", ".ico", ".svg", ".webp", ".tga", ".tif", ".tiff", ".dds",
    ".ogg", ".wav", ".mp3", ".flac", ".aac", ".m4a", ".wma", ".opus",
    ".mp4", ".webm", ".mkv", ".avi", ".mov", ".bk2", ".bik", ".usm",
    ".pdf", ".rtf", ".zip", ".7z", ".gz", ".bz2", ".xz", ".zst", ".tar", ".cab",
))
ASSETS = NON_BINARY_SUFFIXES | frozenset((
    ".pak", ".ucas", ".utoc", ".pck", ".ba2", ".bsa", ".vpk",
    ".wem", ".bnk", ".fsb", ".bank",
    ".archive", ".rpf", ".bdt", ".bhd", ".dcx",
    ".uasset", ".uexp", ".ubulk", ".assets", ".ress", ".bundle",
    ".cas", ".sb", ".toc", ".forge", ".cpk", ".sarc", ".vdf",
    ".sav", ".sl2", ".hkx", ".nif", ".fbx", ".glb", ".gltf",
    ".loc", ".locres", ".shader", ".vtt", ".srt",
))
SCAN_PROGRESS_DELAY = 0.4
PERSIST_INTERVAL = 1.0
MIN_FREE_BYTES = 2 * 1024 * 1024 * 1024


def _cleanup_stale_tmps(tier_dir):
    for subdir in ("cache", "pe-manifest", "elf-manifest"):
        directory = tier_dir / subdir
        try:
            with os.scandir(directory) as entries:
                for entry in entries:
                    if ".tmp." in entry.name:
                        try:
                            os.unlink(entry.path)
                        except OSError:
                            pass
        except OSError:
            pass


def _available_bytes(path):
    try:
        st = os.statvfs(path)
        return st.f_bavail * st.f_frsize
    except OSError:
        return None


def _min_free_bytes(env):
    raw = env.get("BRINEWELL_FEX_PRECOMPILE_MIN_FREE_BYTES")
    if raw is None:
        return MIN_FREE_BYTES
    try:
        return max(0, int(raw))
    except ValueError:
        return MIN_FREE_BYTES


def _compiler_json(stdout):
    try:
        result = json.loads(stdout)
    except json.JSONDecodeError:
        for line in reversed(stdout.splitlines()):
            line = line.strip()
            if line.startswith("{") and line.endswith("}"):
                result = json.loads(line)
                break
        else:
            raise
    if not isinstance(result, dict):
        raise ValueError("compiler output is not a JSON object")
    return result


def _environment(root, env, directory):
    """Reproduce FEXCompatTool's generated config without modifying its files."""
    result = dict(env)
    template = root / "ConfigTemplate.json"
    if template.is_file():
        text = template.read_text()
        provider = env.get("STEAM_COMPAT_GRAPHICS_PROVIDER")
        runtime = env.get("XDG_RUNTIME_DIR") or (f"/run/user/{os.geteuid()}" if Path(f"/run/user/{os.geteuid()}").exists() else env.get("XDG_CACHE_HOME", "~/.cache"))
        mount = str(Path(provider).parent) if provider else runtime + "/fexrootfs/"
        text = text.replace("@FEX_COMPAT_TOOL@", str(root) + "/").replace("@FEX_ROOTFS_PATH@", mount)
        Path(directory, "Config.json").write_text(text)
        result["FEX_APP_CONFIG_LOCATION"] = directory + "/"
    if "FEX_APP_CONFIG" not in env:
        config = {"X87ReducedPrecision": "1"}
        for source, target in (("STEAM_FEX_TSOENABLED", "TSOEnabled"), ("STEAM_FEX_MULTIBLOCK", "Multiblock")):
            if source in env:
                try:
                    config[target] = "1" if int(env[source], 0) else "0"
                except ValueError:
                    config[target] = "0"
        if "STEAM_COMPAT_FEX_CONFIG" in env:
            for target in ("TSOEnabled", "Multiblock"):
                config.pop(target, None)
                match = re.search(target + r":([01])", env["STEAM_COMPAT_FEX_CONFIG"])
                if match:
                    config[target] = match.group(1)
        app = Path(directory, "app_config.json")
        app.write_text(json.dumps({"Config": config}))
        result["FEX_APP_CONFIG"] = str(app)
    return result


def _scan(root, paths, assets=False, cancelled=None):
    files, seen, seen_dirs = {}, set(), set()
    skip_suffixes = ASSETS if assets else NON_BINARY_SUFFIXES
    root_str = str(root)
    for part in paths:
        if cancelled and cancelled[0]:
            break
        start = root / part
        try:
            st = start.stat()
            if not stat.S_ISDIR(st.st_mode):
                continue
            key = (st.st_dev, st.st_ino)
            if key in seen_dirs:
                continue
            seen_dirs.add(key)
        except OSError:
            continue
        stack = [str(start)]
        while stack:
            if cancelled and cancelled[0]:
                break
            directory = stack.pop()
            try:
                with os.scandir(directory) as entries:
                    items = sorted(entries, key=lambda entry: entry.name)
            except OSError:
                continue
            subdirs = []
            for entry in items:
                if cancelled and cancelled[0]:
                    break
                name = entry.name
                try:
                    if entry.is_dir(follow_symlinks=False):
                        if name in ("share", "include") or name.startswith(("i386-", "aarch64-")):
                            continue
                        dir_st = entry.stat(follow_symlinks=False)
                        dir_key = (dir_st.st_dev, dir_st.st_ino)
                        if dir_key not in seen_dirs:
                            seen_dirs.add(dir_key)
                            subdirs.append(entry.path)
                        continue
                    _, ext = os.path.splitext(name)
                    if ext and ext.lower() in skip_suffixes:
                        continue
                    file_st = entry.stat(follow_symlinks=True)
                    if not stat.S_ISREG(file_st.st_mode) or file_st.st_size < 64 or (file_st.st_dev, file_st.st_ino) in seen:
                        continue
                    with open(entry.path, "rb") as stream:
                        magic = stream.read(4)
                    if not (magic.startswith(b"MZ") or magic == b"\x7fELF"):
                        continue
                    seen.add((file_st.st_dev, file_st.st_ino))
                    files[os.path.relpath(entry.path, root_str)] = {"size": file_st.st_size, "mtime_ns": file_st.st_mtime_ns}
                except OSError:
                    continue
            for subdir in reversed(subdirs):
                stack.append(subdir)
    return files


def _valid(tier, record, metadata):
    if not isinstance(record, dict) or any(record.get(k) != v for k, v in metadata.items()):
        return False
    if record.get("status") == "not_applicable":
        return True
    if record.get("status") != "compiled":
        return False
    try:
        for key, size_key, minimum in (("cache_relpath", "cache_size", 64), ("manifest_relpath", "manifest_size", 1)):
            relative = Path(record[key])
            size = record[size_key]
            if relative.is_absolute() or ".." in relative.parts or not isinstance(size, int) or size < minimum or (tier / relative).stat().st_size != size:
                return False
        with (tier / record["cache_relpath"]).open("rb") as stream:
            return stream.read(4) == b"FXCC"
    except (OSError, KeyError, TypeError, ValueError):
        return False


def _load_previous(tier_dir, git, fingerprint):
    try:
        previous = json.loads((tier_dir / "completeness.json").read_text())
        if (isinstance(previous, dict)
                and previous.get("fex_git_hash") == git
                and previous.get("fingerprint") == fingerprint
                and isinstance(previous.get("files"), dict)):
            return previous
    except (OSError, ValueError, AttributeError):
        pass
    return {}


def _acquire_lock(lock, cancelled):
    while True:
        if cancelled[0]:
            return False
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return True
        except BlockingIOError:
            time.sleep(0.05)


def _validate_records(tier_dir, files, old, pool, cancelled):
    candidates = [(name, old[name], meta) for name, meta in files.items() if name in old]
    if not candidates:
        return {}
    if len(candidates) <= 32 or pool is None:
        records = {}
        for name, record, meta in candidates:
            if cancelled[0]:
                break
            if _valid(tier_dir, record, meta):
                records[name] = record
        return records

    def check(entry):
        name, record, meta = entry
        if cancelled[0]:
            return None
        return (name, record) if _valid(tier_dir, record, meta) else None

    records = {}
    for result in pool.map(check, candidates):
        if result is not None:
            records[result[0]] = result[1]
    return records


class _Progress:
    def __init__(self, app):
        self.state = {"v": 1, "run_id": uuid.uuid4().hex, "app_id": app, "phase": "scanning", "completed": 0, "total": 0, "current": ""}
        self.lock = threading.Lock()
        self.last = 0
        self.closed = False
        self.stop = threading.Event()
        self.thread = None

    def send(self, force=False, **changes):
        with self.lock:
            if self.closed:
                return
            if changes.get("phase") in ("done", "cancelled", "failed"):
                self.closed = True
            changed = "phase" in changes and changes["phase"] != self.state["phase"]
            self.state.update(changes)
            now = time.monotonic()
            if not force and not changed and now - self.last < 0.1:
                return
            self.last = now
            data = ("fex-precompile " + json.dumps(self.state, separators=(",", ":"))).encode()
            try:
                with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as sock:
                    sock.setblocking(False)
                    sock.sendto(data, os.environ.get("BRINEWELL_PROGRESS_SOCKET") or b"\0brinewell.game-frame.v1")
            except OSError:
                pass

    def start(self):
        def heartbeat():
            while not self.stop.wait(1):
                self.send(force=True)
        self.thread = threading.Thread(target=heartbeat, daemon=True)
        self.thread.start()

    def close(self):
        self.stop.set()
        if self.thread:
            self.thread.join(timeout=0.5)


def prepare_launch(fex_tool, proton_root, neptune_root, env):
    """Return usable tier directories, or None if the compiler is unavailable."""
    if env.get("BRINEWELL_FEX_PRECOMPILE") == "0":
        return None
    tool = Path(fex_tool).resolve()
    root = tool.parent
    if root.name == "bin" and root.parent.name == "usr":
        root = root.parent.parent
    roots = (root, Path('/usr/lib/brinewell/fex-eac'),
             Path(env.get('HOME') or Path.home()) / '.local/share/Steam/steamapps/common/FEX-Emu')
    root = next((candidate for candidate in roots if (candidate / 'usr/bin/FEXOfflineCompiler').is_file()), None)
    if root is None:
        return None
    compiler = root / 'usr/bin/FEXOfflineCompiler'
    app = next((value.strip() for key in ("STEAM_COMPAT_APP_ID", "SteamGameId", "SteamAppId")
                if (value := env.get(key, "")).strip()), "unknown")
    with tempfile.TemporaryDirectory(prefix="brinewell-fex-config-") as config_dir:
        try:
            compiler_env = _environment(root, env, config_dir)
            probe = subprocess.run([str(compiler), "print-fingerprint"], env=compiler_env, capture_output=True, text=True, timeout=10)
            if probe.returncode:
                return None
            identity = _compiler_json(probe.stdout)
            git, fingerprint = identity["fex_git_hash"], identity["fingerprint"]
            if not all(isinstance(v, str) and re.fullmatch(r"[A-Za-z0-9_-]+", v) for v in (git, fingerprint)):
                return None
        except (OSError, ValueError, KeyError, subprocess.SubprocessError):
            return None
        data = Path(env.get("BRINEWELL_FEX_PRECOMPILE_DIR") or (Path(env.get("XDG_DATA_HOME") or Path.home() / ".local/share") / "brinewell/fex-precompile"))
        def tier(name, source, paths, prefix="", assets=False):
            source = Path(source).resolve()
            digest = hashlib.sha256(os.fsencode(str(source))).hexdigest()[:12]
            directory = data / name / f"{prefix}{digest}-{git[:12]}-{fingerprint}"
            return {"name": name, "root": source, "dir": directory, "paths": paths, "assets": assets}
        tiers = [tier("proton", proton_root, ["files/bin", "files/lib/wine/x86_64-windows", "files/lib/wine/x86_64-unix", "files/lib/x86_64-linux-gnu", "files/lib", "files/lib64"])]
        if neptune_root and Path(neptune_root).is_dir():
            tiers.append(tier("neptune", neptune_root, ["x86_64-windows", "x86_64-unix", "bridge/x86_64"]))
        game = env.get("STEAM_COMPAT_INSTALL_PATH")
        if game and Path(game).is_dir():
            tiers.append(tier("games", game, ["."], app + "-", True))
        locks = []
        progress = None
        progress_timer = None
        progress_enabled = True
        progress_lock = threading.Lock()
        active = set()
        active_lock = threading.Lock()
        old_handlers = {}
        cancelled = [False]
        errors = False

        def start_progress():
            nonlocal progress
            with progress_lock:
                if not progress_enabled or progress is not None or cancelled[0]:
                    return
                progress = _Progress(app)
                progress.send(force=True)
                progress.start()

        def stop_progress_timer(disable=False):
            nonlocal progress_timer, progress_enabled
            with progress_lock:
                if disable:
                    progress_enabled = False
                timer = progress_timer
                progress_timer = None
            if timer is not None:
                timer.cancel()

        def persist(item):
            tmp = item["dir"] / "completeness.json.tmp"
            complete = len(item["records"]) == len(item["files"]) and not cancelled[0]
            tmp.write_text(json.dumps({"fex_git_hash": git, "fingerprint": fingerprint, "complete": complete, "files": item["records"]}, sort_keys=True))
            os.replace(tmp, item["dir"] / "completeness.json")

        def cached_tiers():
            return [tier_item["dir"] for tier_item in tiers if (tier_item["dir"] / "cache").is_dir()]

        try:
            def handle(signum, frame):
                cancelled[0] = True
            if threading.current_thread() is threading.main_thread():
                for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
                    old_handlers[sig] = signal.signal(sig, handle)

            for item in tiers:
                item["dir"].mkdir(parents=True, exist_ok=True)
                lock = (item["dir"] / ".lock").open("a+")
                locks.append(lock)
                if not _acquire_lock(lock, cancelled):
                    return cached_tiers()
                _cleanup_stale_tmps(item["dir"])
                item["previous"] = _load_previous(item["dir"], git, fingerprint)

            if any(not item["previous"].get("complete") for item in tiers):
                start_progress()
            else:
                timer = threading.Timer(SCAN_PROGRESS_DELAY, start_progress)
                timer.daemon = True
                with progress_lock:
                    progress_timer = timer
                timer.start()

            def compile_file(item, name, metadata):
                try:
                    with active_lock:
                        if cancelled[0]:
                            return None
                        process = subprocess.Popen([str(compiler), "compile-static", "--outdir", str(item["dir"]), str(item["root"] / name)], env=compiler_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                        active.add(process)
                    try:
                        out, err = process.communicate()
                    finally:
                        with active_lock:
                            active.discard(process)
                    if process.returncode == 2:
                        return dict(metadata, status="not_applicable")
                    if process.returncode != 0:
                        raise ValueError(f"exit {process.returncode}: {err.strip()}")
                    output = _compiler_json(out)
                    record = dict(metadata, status="compiled", cache_relpath=output["cache_relpath"], manifest_relpath=output["manifest_relpath"])
                    for path_key, size_key in (("cache_relpath", "cache_size"), ("manifest_relpath", "manifest_size")):
                        relative = Path(record[path_key])
                        if relative.is_absolute() or ".." in relative.parts:
                            raise ValueError("invalid cache output path")
                        record[size_key] = (item["dir"] / relative).stat().st_size
                    if not _valid(item["dir"], record, metadata):
                        raise ValueError("missing or invalid cache output")
                    return record
                except (OSError, ValueError, KeyError, TypeError) as exc:
                    print(f"brinewell-fex-precompile: {name}: {exc}", file=sys.stderr)
                    return None

            workers = min(6, os.cpu_count() or 4)
            with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
                for item in tiers:
                    if cancelled[0]:
                        return cached_tiers()
                    item["files"] = _scan(item["root"], item["paths"], item["assets"], cancelled=cancelled)
                    if cancelled[0]:
                        return cached_tiers()
                    old = item["previous"].get("files", {})
                    item["records"] = _validate_records(item["dir"], item["files"], old, pool, cancelled)
                    if cancelled[0]:
                        return cached_tiers()
                    item["todo"] = sorted(
                        [(name, meta) for name, meta in item["files"].items() if name not in item["records"]],
                        key=lambda entry: (-entry[1]["size"], entry[0]),
                    )
                    item["complete"] = not item["todo"]

                if all(item["complete"] for item in tiers):
                    for item in tiers:
                        if not item["previous"].get("complete"):
                            persist(item)
                    stop_progress_timer(disable=True)
                    return [item["dir"] for item in tiers]

                min_free = _min_free_bytes(env)
                avail = _available_bytes(data)
                if avail is not None and avail < min_free:
                    print(f"brinewell-fex-precompile: skipping new compilations (free {avail} < {min_free} bytes)", file=sys.stderr)
                    stop_progress_timer(disable=True)
                    return cached_tiers()

                stop_progress_timer(disable=False)
                start_progress()
                if progress is None:
                    return cached_tiers()

                overall_total = sum(len(item["todo"]) for item in tiers)
                completed = 0
                for item in tiers:
                    if not item["todo"]:
                        continue
                    phase_name = "game" if item["name"] == "games" else item["name"]
                    progress.send(
                        phase=phase_name,
                        completed=completed,
                        total=overall_total,
                        current=Path(item["todo"][0][0]).name,
                    )
                    todo = iter(item["todo"])
                    futures = {}
                    cancel_started = None
                    last_persist = time.monotonic()
                    dirty = False
                    while True:
                        while len(futures) < workers and not cancelled[0]:
                            entry = next(todo, None)
                            if entry is None:
                                break
                            name, meta = entry
                            futures[pool.submit(compile_file, item, name, meta)] = name
                        if cancelled[0]:
                            if cancel_started is None:
                                cancel_started = time.monotonic()
                            with active_lock:
                                for process in list(active):
                                    try:
                                        if time.monotonic() - cancel_started >= 0.5:
                                            process.kill()
                                        else:
                                            process.terminate()
                                    except ProcessLookupError:
                                        pass
                        if not futures:
                            break
                        finished, _ = concurrent.futures.wait(futures, timeout=0.1, return_when=concurrent.futures.FIRST_COMPLETED)
                        for future in finished:
                            name = futures.pop(future)
                            record = future.result()
                            if record is None:
                                if not cancelled[0]:
                                    errors = True
                            else:
                                item["records"][name] = record
                                dirty = True
                            completed += 1
                            active_name = next(iter(futures.values()), name)
                            progress.send(completed=completed, current=Path(active_name).name)
                        if dirty and time.monotonic() - last_persist >= PERSIST_INTERVAL:
                            persist(item)
                            last_persist = time.monotonic()
                            dirty = False
                    persist(item)
                    if cancelled[0]:
                        break
            return cached_tiers()
        finally:
            stop_progress_timer(disable=True)
            with progress_lock:
                active_progress = progress
            if active_progress:
                active_progress.close()
                active_progress.send(force=True, phase="cancelled" if cancelled[0] else "failed" if errors or sys.exc_info()[0] else "done")
            for sig, handler in old_handlers.items():
                signal.signal(sig, handler)
            for lock in reversed(locks):
                lock.close()
