import importlib.machinery
import importlib.util
from pathlib import Path
import tempfile
import unittest

SCRIPT = (Path(__file__).resolve().parents[2]
          / "runtime/guest/rootfs/usr/lib/brinewell/brinewell-memory-guard")
_loader = importlib.machinery.SourceFileLoader("brinewell_memory_guard", str(SCRIPT))
_spec = importlib.util.spec_from_loader(_loader.name, _loader)
guard_mod = importlib.util.module_from_spec(_spec)
_loader.exec_module(guard_mod)


class MemoryGuardTests(unittest.TestCase):
    def _make_tree(self, td, mem_kib=16 * 1024 * 1024):
        root = Path(td)
        cg = root / "cgroup"
        proc = root / "proc"
        steam_svc = cg / "user.slice/user-1000.slice/user@1000.service/session.slice/steam.service"
        app_slice = cg / "user.slice/user-1000.slice/user@1000.service/app.slice"
        steam_svc.mkdir(parents=True)
        app_slice.mkdir(parents=True)
        (steam_svc / "memory.high").write_text("max\n")
        (steam_svc / "memory.current").write_text(f"{2500 * 1024 * 1024}\n")
        (steam_svc / "memory.reclaim").write_text("")
        proc.mkdir(parents=True)
        (proc / "meminfo").write_text(f"MemTotal:       {mem_kib} kB\n")
        return cg, proc, steam_svc, app_slice

    def _add_proc(self, proc, pid, comm, start_ticks, cpu_ticks, rss_kib):
        pdir = proc / str(pid)
        pdir.mkdir(parents=True, exist_ok=True)
        (pdir / "comm").write_text(comm + "\n")
        # fields after ') ': 0=state, 11=utime, 12=stime, 19=starttime
        fields = ["S"] + ["0"] * 25
        fields[11] = str(cpu_ticks)
        fields[12] = "0"
        fields[19] = str(start_ticks)
        (pdir / "stat").write_text(f"{pid} ({comm}) " + " ".join(fields) + "\n")
        (pdir / "status").write_text(f"Name:\t{comm}\nVmRSS:\t{rss_kib} kB\n")
        (pdir / "maps").write_text(
            "00400000-00410000 r-xp 00000000 00:00 0 /bin/app\n"
            "10000000-11000000 rw-p 00000000 00:00 0 \n"
            "20000000-20001000 rw-p 00000000 00:00 0 \n"
            "30000000-31000000 rw-s 00000000 00:00 0 /dev/shm/x\n"
            "40000000-40200000 rw-p 00000000 00:00 0 [heap]\n"
        )

    def test_target_scales_with_guest_ram_and_env(self):
        with tempfile.TemporaryDirectory() as td:
            _, proc, _, _ = self._make_tree(td, mem_kib=8 * 1024 * 1024)
            self.assertEqual(guard_mod.target_steam_high_bytes({}, proc), 384 << 20)
            self.assertEqual(
                guard_mod.target_steam_high_bytes({"BRINEWELL_STEAM_GAME_MEMORY_HIGH_MIB": "0"}, proc), 0
            )
            self.assertEqual(
                guard_mod.target_steam_high_bytes({"BRINEWELL_STEAM_GAME_MEMORY_HIGH_MIB": "256"}, proc),
                256 << 20,
            )
        with tempfile.TemporaryDirectory() as td:
            _, proc, _, _ = self._make_tree(td, mem_kib=16 * 1024 * 1024)
            self.assertEqual(guard_mod.target_steam_high_bytes({}, proc), 512 << 20)

    def test_steam_throttled_during_game_and_restored_on_exit(self):
        with tempfile.TemporaryDirectory() as td:
            cg, proc, steam_svc, app_slice = self._make_tree(td)
            g = guard_mod.SteamMemoryGuard(cg, proc, target_bytes=512 << 20)

            # Idle: untouched
            g.step(now=10.0)
            self.assertEqual((steam_svc / "memory.high").read_text().strip(), "max")

            # Game scope appears: waits for settle window
            scope = app_slice / "app-steam-app1245620-3000.scope"
            scope.mkdir()
            (scope / "cgroup.procs").write_text("3000\n")
            self._add_proc(proc, 3000, "eldenring.exe", 100, 50, 4_000_000)

            g.step(now=11.0)
            self.assertEqual((steam_svc / "memory.high").read_text().strip(), "max")

            # Past settle window: throttle + reclaim applied
            g.step(now=15.0)
            self.assertEqual((steam_svc / "memory.high").read_text().strip(), str(512 << 20))
            self.assertEqual((steam_svc / "memory.reclaim").read_text().strip(), str(1024 << 20))

            # Game exits: restored immediately to max
            (scope / "cgroup.procs").write_text("")
            g.step(now=20.0)
            self.assertEqual((steam_svc / "memory.high").read_text().strip(), "max")

    def test_idle_epic_web_helper_paged_out_only_when_idle(self):
        with tempfile.TemporaryDirectory() as td:
            cg, proc, _steam_svc, app_slice = self._make_tree(td)
            paged = []

            def fake_pageout(pid, proc_root=None):
                ranges = guard_mod.anon_writable_ranges(pid, proc_root=proc_root)
                total = sum(sz for _, sz in ranges)
                paged.append((pid, total))
                return total

            g = guard_mod.SteamMemoryGuard(cg, proc, target_bytes=512 << 20, pageout_fn=fake_pageout)
            scope = app_slice / "app-steam-app2358720-4000.scope"
            scope.mkdir()
            (scope / "cgroup.procs").write_text("4000\n4001\n")
            self._add_proc(proc, 4000, "b1-win64-shippi", 100, 100, 3_000_000)
            self._add_proc(proc, 4001, "EpicWebHelper.e", 200, 50, 200_000)

            # Active helper (CPU advancing) must never be paged out
            g.step(now=100.0)
            self._add_proc(proc, 4001, "EpicWebHelper.e", 200, 60, 200_000)
            g.step(now=125.0)
            self._add_proc(proc, 4001, "EpicWebHelper.e", 200, 70, 200_000)
            g.step(now=140.0)
            self.assertEqual(paged, [])

            # Idle for 15+ seconds and age >= 30s -> paged out once (anon + [heap] only)
            g.step(now=156.0)
            self.assertEqual(paged, [(4001, (16 << 20) + (2 << 20))])

            # Cooldown prevents immediate repeat
            g.step(now=170.0)
            self.assertEqual(len(paged), 1)

            # Main game binary was never touched
            self.assertTrue(all(pid == 4001 for pid, _ in paged))


if __name__ == "__main__":
    unittest.main()
