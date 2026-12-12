#!/bin/bash
# Check the default latency policy through the packaged worker entry point.
# The worker requires its three ring wake ports to be registered with the
# child task at spawn time (virglrenderer/server/render_context.c), so this
# harness builds a small probe -- mirroring the production spawner in
# virglrenderer/server/render_spawn.c -- that posix_spawns the worker with
# three real Mach semaphores instead of Popen'ing it directly.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
python3 - "${1:-$ROOT/build/Brinewell.app}" <<'PY'
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile

app = Path(sys.argv[1]).resolve() / 'Contents'
worker = app / 'Helpers/virgl_render_server'
adapter = app / 'Frameworks/libd3dmetal-native.dylib'
vulkan_driver = app / 'Frameworks/libvulkan_kosmickrisp.dylib'
assert worker.is_file(), f'Missing packaged worker: {worker}'
assert adapter.is_file(), f'Missing Neptune adapter: {adapter}'
assert vulkan_driver.is_file(), f'Missing packaged Vulkan driver: {vulkan_driver}'

# virglrenderer.h flags used by Brinewell's render-server processes.
common_flags = 2 | (1 << 7) | (1 << 8) | (1 << 9)
neptune_flag = 1 << 15
venus_flag = 1 << 6
for binary in (worker, adapter):
    assert subprocess.check_output(['lipo', '-archs', binary], text=True).split() == ['arm64'], binary

# Spawn the packaged worker the way the production render server does:
# three Mach semaphores registered as the child's task registered ports in
# RENDER_WAKE_PORT_* order, plus the context socketpair.  The probe exits
# with the worker's exit status.
PROBE_C = r'''
#include <crt_externs.h>
#include <errno.h>
#include <mach/mach.h>
#include <mach/semaphore.h>
#include <mach/task.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

/* Not declared by the SDK <spawn.h>; exported by libSystem. */
extern int posix_spawnattr_set_registered_ports_np(posix_spawnattr_t *,
                                                   const mach_port_t *,
                                                   uint32_t);

#define WAKE_PORT_COUNT 3

int
main(int argc, char **argv)
{
   if (argc != 5) {
      fprintf(stderr, "usage: %s <worker> <init-flags> <ctx-id> <ctx-name>\n",
              argv[0]);
      return 2;
   }
   char *const worker = argv[1];
   char *const flags_str = argv[2];
   char *const id_str = argv[3];
   char *const name = argv[4];

   int fds[2];
   if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds)) {
      fprintf(stderr, "probe: socketpair failed: %s\n", strerror(errno));
      return 2;
   }

   mach_port_t ports[WAKE_PORT_COUNT] = { MACH_PORT_NULL };
   for (int i = 0; i < WAKE_PORT_COUNT; i++) {
      semaphore_t sem;
      if (semaphore_create(mach_task_self(), &sem, SYNC_POLICY_FIFO, 0)) {
         fprintf(stderr, "probe: semaphore_create failed\n");
         return 2;
      }
      ports[i] = sem;
   }

   posix_spawnattr_t attr;
   if (posix_spawnattr_init(&attr) != 0)
      return 2;
   posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
   if (posix_spawnattr_set_registered_ports_np(&attr, ports, WAKE_PORT_COUNT)) {
      fprintf(stderr, "probe: failed to register worker ports\n");
      posix_spawnattr_destroy(&attr);
      return 2;
   }

   posix_spawn_file_actions_t file_actions;
   if (posix_spawn_file_actions_init(&file_actions) != 0) {
      posix_spawnattr_destroy(&attr);
      return 2;
   }
   posix_spawn_file_actions_addinherit_np(&file_actions, STDIN_FILENO);
   posix_spawn_file_actions_addinherit_np(&file_actions, STDOUT_FILENO);
   posix_spawn_file_actions_addinherit_np(&file_actions, STDERR_FILENO);
   posix_spawn_file_actions_addinherit_np(&file_actions, fds[0]);

   char fd_str[16];
   snprintf(fd_str, sizeof(fd_str), "%d", fds[0]);
   char *const spawn_argv[] = {
      worker,
      "--worker-context-fd", fd_str,
      "--worker-context-id", id_str,
      "--worker-context-init-flags", flags_str,
      "--worker-context-name", name,
      NULL,
   };

   pid_t pid = -1;
   int ret = posix_spawn(&pid, worker, &file_actions, &attr, spawn_argv,
                         *_NSGetEnviron());
   posix_spawn_file_actions_destroy(&file_actions);
   posix_spawnattr_destroy(&attr);
   /* The child owns its socketpair end now; closing both probe copies
    * leaves EOF as the only readable state, so the worker exits cleanly
    * right after initialization. */
   close(fds[0]);
   close(fds[1]);

   if (ret != 0) {
      fprintf(stderr, "probe: posix_spawn failed: %s\n", strerror(ret));
      return 2;
   }

   int status = 0;
   if (waitpid(pid, &status, 0) < 0) {
      fprintf(stderr, "probe: waitpid failed: %s\n", strerror(errno));
      return 2;
   }
   if (!WIFEXITED(status))
      return 2;
   return WEXITSTATUS(status);
}
'''

with tempfile.TemporaryDirectory() as tmpdir:
    probe = Path(tmpdir) / 'worker_probe'
    compiled = subprocess.run(['xcrun', 'clang', '-arch', 'arm64', '-x', 'c', '-',
                               '-o', str(probe)],
                              input=PROBE_C, text=True, capture_output=True)
    assert compiled.returncode == 0, compiled.stderr

    base_env = dict(os.environ, NPT_BACKEND='d3dmetal', DMN_LOG='warn',
                    NPT_D3D11_LIBRARY_PATH=str(adapter), NPT_DXGI_LIBRARY_PATH=str(adapter),
                    NPT_D3D12_LIBRARY_PATH=str(adapter))
    # Venus resolves its Vulkan driver through VKR_VULKAN_DRIVER, exactly
    # like the packaged app (Runtime.swift sets it to the bundled driver).
    runs = ((neptune_flag, {}, 'Neptune'),
            (venus_flag, {'VKR_VULKAN_DRIVER': str(vulkan_driver)}, 'Venus'))
    for backend, extra_env, name in runs:
        env = dict(base_env, **extra_env)
        command = [str(probe), str(worker), str(common_flags | backend),
                   '9203', 'DefaultPolicyProbe']
        process = subprocess.Popen(command, env=env, start_new_session=True,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   text=True)
        try:
            output, _ = process.communicate(timeout=20)
        except subprocess.TimeoutExpired:
            # Kill the probe and the worker it spawned (same process group).
            os.killpg(process.pid, signal.SIGKILL)
            process.communicate()
            raise
        assert process.returncode == 0, output
        if backend == neptune_flag:
            policy = re.search(r'base=0x([0-9a-f]+) throughput=0x([0-9a-f]+)', output)
            assert policy is not None, output
            assert int(policy[1], 16) == 0xff0001, output  # LATENCY_QOS_TIER_0
            assert int(policy[2], 16) == 0, output  # THROUGHPUT_QOS_TIER_UNSPECIFIED
            assert 'Neptune renderer initialized' in output, output
        else:
            assert 'latency tier 0' not in output, output
        print(f'PASS: arm64 {name} worker startup and default latency policy')
PY