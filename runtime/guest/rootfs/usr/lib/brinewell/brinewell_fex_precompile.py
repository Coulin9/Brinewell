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
import subprocess
import sys
import tempfile
import threading
import time
import uuid

ASSETS = set(".pak .ucas .utoc .pck .ba2 .bsa .vpk .mp4 .webm .bk2 .wem .bnk .dds .png .jpg .jpeg .ogg .wav .mp3 .ttf .otf .txt .json .xml .ini .cfg .lua .py .hlsl .cso .spv .dxbc .dxil .pdb .dmp .log".split())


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


def _scan(root, paths, assets=False):
    files, seen = {}, set()
    for part in paths:
        start = root / part
        for base, dirs, names in os.walk(start):
            dirs[:] = sorted(d for d in dirs if d not in ("share", "include") and not d.startswith(("i386-", "aarch64-")))
            for name in sorted(names):
                path = Path(base) / name
                if assets and path.suffix.lower() in ASSETS:
                    continue
                try:
                    st = path.stat()
                    if not path.is_file() or st.st_size < 64 or (st.st_dev, st.st_ino) in seen:
                        continue
                    with path.open("rb") as stream:
                        magic = stream.read(4)
                    if not (magic.startswith(b"MZ") or magic == b"\x7fELF"):
                        continue
                    seen.add((st.st_dev, st.st_ino))
                    files[str(path.relative_to(root))] = {"size": st.st_size, "mtime_ns": st.st_mtime_ns}
                except OSError:
                    continue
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
        active = set()
        active_lock = threading.Lock()
        old_handlers = {}
        cancelled = [False]
        errors = False
        try:
            for item in tiers:
                item["dir"].mkdir(parents=True, exist_ok=True)
                lock = (item["dir"] / ".lock").open("a+")
                locks.append(lock)
                fcntl.flock(lock, fcntl.LOCK_EX)
                item["files"] = _scan(item["root"], item["paths"], item["assets"])
                try:
                    previous = json.loads((item["dir"] / "completeness.json").read_text())
                    if previous.get("fex_git_hash") != git or previous.get("fingerprint") != fingerprint or not isinstance(previous.get("files"), dict):
                        previous = {}
                except (OSError, ValueError, AttributeError):
                    previous = {}
                old = previous.get("files", {})
                item["records"] = {name: old[name] for name, meta in item["files"].items() if name in old and _valid(item["dir"], old[name], meta)}
                item["todo"] = [(name, meta) for name, meta in item["files"].items() if name not in item["records"]]
                item["complete"] = not item["todo"]
            if all(item["complete"] for item in tiers):
                return [item["dir"] for item in tiers]
            progress = _Progress(app)
            progress.send(force=True)
            progress.start()
            def handle(signum, frame):
                cancelled[0] = True
            if threading.current_thread() is threading.main_thread():
                for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
                    old_handlers[sig] = signal.signal(sig, handle)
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
            overall_total = sum(len(item["todo"]) for item in tiers)
            completed = 0
            workers = min(6, os.cpu_count() or 4)
            def persist(item):
                tmp = item["dir"] / "completeness.json.tmp"
                complete = len(item["records"]) == len(item["files"]) and not cancelled[0]
                tmp.write_text(json.dumps({"fex_git_hash": git, "fingerprint": fingerprint, "complete": complete, "files": item["records"]}, sort_keys=True))
                os.replace(tmp, item["dir"] / "completeness.json")
            with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
                for item in tiers:
                    if not item["todo"]:
                        continue
                    progress.send(phase="game" if item["name"] == "games" else item["name"], completed=completed, total=overall_total, current="")
                    todo = iter(item["todo"])
                    futures = {}
                    cancel_started = None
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
                            completed += 1
                            persist(item)
                            progress.send(completed=completed, current=Path(name).name)
                    persist(item)
                    if cancelled[0]:
                        break
            return [item["dir"] for item in tiers if (item["dir"] / "cache").is_dir()]
        finally:
            if progress:
                progress.close()
                progress.send(force=True, phase="cancelled" if cancelled[0] else "failed" if errors or sys.exc_info()[0] else "done")
            for sig, handler in old_handlers.items():
                signal.signal(sig, handler)
            for lock in reversed(locks):
                lock.close()
