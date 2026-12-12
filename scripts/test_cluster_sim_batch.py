"""Filesystem tests for local batch attempt publication."""

from concurrent.futures import ThreadPoolExecutor
import errno
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

from scripts import cluster_sim_batch as batch


class CommitTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        self.job = root / "job"
        self.job.mkdir()
        self.marker = self.job / "COMMITTED"

        for number in (1, 2):
            attempt = self.job / f"attempt_{number}"
            attempt.mkdir()
            with (attempt / "summary.json").open("w", encoding="utf-8") as file:
                file.write(f'{{"attempt": {number}}}\n')
                file.flush()
                os.fsync(file.fileno())
            self.sync_directory(attempt)
        self.sync_directory(self.job)
        self.sync_directory(root)

    @staticmethod
    def sync_directory(path):
        fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)

    def child(self, body):
        setup = (
            "import os, sys\n"
            "from pathlib import Path\n"
            "from unittest.mock import patch\n"
            "from scripts import cluster_sim_batch as batch\n"
            "job = Path(sys.argv[1])\n"
        )
        return subprocess.run(
            [sys.executable, "-B", "-c", setup + body, str(self.job)],
            timeout=10,
            check=False,
        )

    def assert_winner(self, number):
        name = f"attempt_{number}"
        self.assertEqual(os.readlink(self.marker), name)
        winner = batch._read_committed(self.job)
        self.assertEqual(winner, self.job / name)
        self.assertEqual(
            (winner / "summary.json").read_text(encoding="utf-8"),
            f'{{"attempt": {number}}}\n',
        )

    def test_concurrent_publish_and_late_retry(self):
        barrier = threading.Barrier(2, timeout=5)
        real_symlink = os.symlink

        def race_at_symlink(*args, **kwargs):
            barrier.wait()
            return real_symlink(*args, **kwargs)

        def publish(number):
            try:
                batch._publish_commit(self.job, f"attempt_{number}")
            except FileExistsError:
                return None
            return number

        with patch.object(batch.os, "symlink", side_effect=race_at_symlink):
            with ThreadPoolExecutor(max_workers=2) as pool:
                results = list(pool.map(publish, (1, 2)))

        winners = [number for number in results if number is not None]
        self.assertEqual(len(winners), 1)
        winner = winners[0]
        self.assert_winner(winner)
        with self.assertRaises(FileExistsError):
            batch._publish_commit(self.job, f"attempt_{3 - winner}")
        self.assert_winner(winner)

    def test_crash_before_publish_allows_retry(self):
        writer = self.child(
            "with patch.object(batch.os, 'symlink', "
            "side_effect=lambda *args, **kwargs: os._exit(71)):\n"
            "    batch._publish_commit(job, 'attempt_1')\n"
        )
        self.assertEqual(writer.returncode, 71)
        self.assertFalse(os.path.lexists(self.marker))
        with self.assertRaises(FileNotFoundError):
            batch._read_committed(self.job)
        batch._publish_commit(self.job, "attempt_2")
        self.assert_winner(2)

    def test_successful_publish_survives_exit_and_fresh_process_reads(self):
        writer = self.child(
            "batch._publish_commit(job, 'attempt_1')\n"
            "os._exit(72)\n"
        )
        self.assertEqual(writer.returncode, 72)
        reader = self.child(
            "winner = batch._read_committed(job)\n"
            "assert winner == job / 'attempt_1'\n"
            "payload = (winner / 'summary.json').read_text(encoding='utf-8')\n"
            "assert payload == '{\"attempt\": 1}\\n'\n"
        )
        reader.check_returncode()
        self.assert_winner(1)

    def test_parent_sync_failure_preserves_link_and_propagates_error(self):
        failure = OSError(errno.EIO, "injected directory sync failure")

        def fail_parent_sync(fd):
            self.assertTrue(os.path.samestat(os.fstat(fd), self.job.stat()))
            self.assertEqual(os.readlink(self.marker), "attempt_1")
            raise failure

        with patch.object(batch.os, "fsync", side_effect=fail_parent_sync) as sync:
            with self.assertRaises(OSError) as caught:
                batch._publish_commit(self.job, "attempt_1")
            self.assertIs(caught.exception, failure)
            self.assert_winner(1)
            for retry in ("attempt_1", "attempt_2"):
                with self.subTest(retry=retry), self.assertRaises(FileExistsError):
                    batch._publish_commit(self.job, retry)
            sync.assert_called_once()
        self.assert_winner(1)

    def test_invalid_targets_are_rejected_on_publish_and_read(self):
        outside = self.job.parent / "attempt_3"
        outside.mkdir()
        (self.job / "attempt_4").symlink_to("attempt_1")
        (self.job / "attempt_5").touch()
        invalid_targets = (
            (str(self.job / "attempt_1"), ValueError),
            ("../attempt_3", ValueError),
            ("./attempt_1", ValueError),
            ("attempt_1/", ValueError),
            ("attempt_0", ValueError),
            ("attempt_-1", ValueError),
            ("attempt_01", ValueError),
            ("attempt_1\n", ValueError),
            ("attempt_4", NotADirectoryError),
            ("attempt_5", NotADirectoryError),
            ("attempt_6", FileNotFoundError),
        )
        for target, error in invalid_targets:
            with self.subTest(target=target):
                with self.assertRaises(error):
                    batch._publish_commit(self.job, target)
                self.assertFalse(os.path.lexists(self.marker))
                self.marker.symlink_to(target)
                try:
                    with self.assertRaises(error):
                        batch._read_committed(self.job)
                finally:
                    self.marker.unlink()

    def test_regular_file_commit_marker_is_rejected_and_preserved(self):
        self.marker.touch()
        with self.assertRaises(OSError):
            batch._read_committed(self.job)
        with self.assertRaises(FileExistsError):
            batch._publish_commit(self.job, "attempt_1")
        self.assertFalse(self.marker.is_symlink())


class OrchestrationAndClusterTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def test_domain_allocator_enforces_range_and_exclusivity(self):
        lease_dir = self.root / "domain_leases"
        alloc = batch.DomainIdAllocator(20, 22, lease_dir=lease_dir)
        self.addCleanup(alloc.close)
        d1 = alloc.acquire()
        d2 = alloc.acquire()
        d3 = alloc.acquire()
        self.assertEqual({d1, d2, d3}, {20, 21, 22})
        with self.assertRaises(batch.DomainExhaustedError):
            alloc.acquire()
        alloc.release(d2)
        self.assertEqual(alloc.acquire(), d2)
        with self.assertRaises(ValueError):
            batch.DomainIdAllocator(10, 30, lease_dir=lease_dir)

    def test_parallel_independent_batches_get_disjoint_domains_and_reuse_after_exit(self):
        lease_dir = self.root / "shared_leases"
        barrier_dir = self.root / "barrier"
        barrier_dir.mkdir()
        script_dir = str(Path(batch.__file__).resolve().parent)
        runner = (
            "import json, os, pathlib, sys, time\n"
            f"sys.path.insert(0, {script_dir!r})\n"
            "import cluster_sim_batch as batch\n"
            "work_root = pathlib.Path(sys.argv[1])\n"
            "lease_dir = pathlib.Path(sys.argv[2])\n"
            "barrier_dir = pathlib.Path(sys.argv[3])\n"
            "tag = sys.argv[4]\n"
            "lock_path = pathlib.Path(sys.argv[5])\n"
            "worker = (\n"
            "    'import json, os, pathlib, time\\n'\n"
            "    f'bdir = pathlib.Path({str(barrier_dir)!r})\\n'\n"
            "    f'(bdir / \"ready_{tag}\").write_text(os.environ[\"ROS_DOMAIN_ID\"])\\n'\n"
            "    'deadline = time.time() + 5.0\\n'\n"
            "    'while time.time() < deadline and not ((bdir / \"ready_a\").exists() and (bdir / \"ready_b\").exists()):\\n'\n"
            "    '    time.sleep(0.02)\\n'\n"
            "    'time.sleep(0.15)\\n'\n"
            ")\n"
            "winners = batch.run_local_pool_batch(\n"
            "    work_root, [(f'job_{tag}', 1, [sys.executable, '-B', '-c', worker])],\n"
            "    concurrency=1, nightly_lock_path=lock_path, domain_min=20, domain_max=22,\n"
            "    domain_lease_dir=lease_dir,\n"
            ")\n"
            "summary = batch.validate_summary_file(winners[f'job_{tag}'])\n"
            "print(summary['ros_domain_id'])\n"
        )
        lock_path = self.root / "nonexistent.lock"
        w1 = self.root / "batch_a"
        w2 = self.root / "batch_b"
        w1.mkdir()
        w2.mkdir()
        p1 = subprocess.Popen(
            [sys.executable, "-B", "-c", runner, str(w1), str(lease_dir), str(barrier_dir), "a", str(lock_path)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        p2 = subprocess.Popen(
            [sys.executable, "-B", "-c", runner, str(w2), str(lease_dir), str(barrier_dir), "b", str(lock_path)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        out1, err1 = p1.communicate(timeout=15)
        out2, err2 = p2.communicate(timeout=15)
        self.assertEqual(p1.returncode, 0, err1)
        self.assertEqual(p2.returncode, 0, err2)
        d1, d2 = int(out1.strip()), int(out2.strip())
        self.assertNotEqual(d1, d2)
        self.assertEqual({d1, d2}, {20, 21})

        # After both batches exit, domain 20 is released and reusable.
        alloc = batch.DomainIdAllocator(20, 22, lease_dir=lease_dir)
        self.addCleanup(alloc.close)
        self.assertEqual(alloc.acquire(), 20)

    def test_local_pool_rejects_mismatched_or_failed_summary_json(self):
        cases = [
            ("wrong_job", {"job_id": "other", "attempt_id": 1, "exit_code": 0}),
            ("wrong_attempt", {"job_id": "wrong_attempt", "attempt_id": 9, "exit_code": 0}),
            ("nonzero_exit", {"job_id": "nonzero_exit", "attempt_id": 1, "exit_code": 7}),
            ("bad_type", {"job_id": "bad_type", "attempt_id": "1", "exit_code": False}),
        ]
        lease_dir = self.root / "summary_leases"
        for job_id, payload in cases:
            with self.subTest(job_id=job_id):
                work_root = self.root / f"work_{job_id}"
                work_root.mkdir()
                worker = (
                    "import json, os, pathlib\n"
                    f"payload = {payload!r}\n"
                    "(pathlib.Path(os.environ['LM_ATTEMPT_DIR']) / 'summary.json').write_text(json.dumps(payload))\n"
                )
                winners = batch.run_local_pool_batch(
                    work_root,
                    [(job_id, 1, [sys.executable, "-B", "-c", worker])],
                    concurrency=1,
                    nightly_lock_path=self.root / "nonexistent.lock",
                    domain_lease_dir=lease_dir,
                )
                self.assertEqual(winners, {})
                self.assertFalse(os.path.lexists(work_root / job_id / "COMMITTED"))

    def test_local_pool_dual_attempt_competition_and_isolation_env(self):
        work_root = self.root / "local_work"
        work_root.mkdir()
        worker_code = (
            "import json, os, pathlib\n"
            "assert os.environ['KEEP_ROS_DOMAIN_ID'] == '1'\n"
            "d = int(os.environ['ROS_DOMAIN_ID'])\n"
            "assert 20 <= d <= 220\n"
            "ad = pathlib.Path(os.environ['LM_ATTEMPT_DIR'])\n"
            "print(json.dumps({'domain': d, 'dir': str(ad)}))\n"
        )
        cmd = [sys.executable, "-B", "-c", worker_code]
        winners = batch.run_local_pool_batch(
            work_root,
            [("shard_a", 1, cmd), ("shard_a", 2, cmd), ("shard_b", 1, cmd)],
            concurrency=2,
            nightly_lock_path=self.root / "nonexistent.lock",
        )
        self.assertEqual(set(winners.keys()), {"shard_a", "shard_b"})
        self.assertIn(winners["shard_a"].name, {"attempt_1", "attempt_2"})
        self.assertEqual(winners["shard_b"].name, "attempt_1")
        summary_b = batch.validate_summary_file(winners["shard_b"])
        self.assertEqual(summary_b["job_id"], "shard_b")
        self.assertEqual(summary_b["exit_code"], 0)

    def test_short_writes_and_symlink_summary(self):
        payload = {"job_id": "a", "attempt_id": 1, "exit_code": 0}
        real_write = os.write
        with patch.object(os, "write", side_effect=lambda fd, buf: real_write(fd, buf[:5])):
            summary = batch.write_summary_durable(self.root, payload)
        self.assertEqual(batch.validate_summary_file(self.root), payload)
        other = self.root / "other"
        other.mkdir()
        (other / "summary.json").symlink_to(summary)
        with self.assertRaises(ValueError):
            batch.validate_summary_file(other)

    def test_rejects_ambiguous_job_or_attempt_directories(self):
        root = self.root / "work"
        root.mkdir()
        (root / "alias").symlink_to(self.root, target_is_directory=True)
        for job, attempt in [(".", 1), ("..", 2), ("alias", 3), ("ok", True), ("ok", 1.5)]:
            with self.subTest(job=job, attempt=attempt), self.assertRaises(ValueError):
                batch._prepare_attempt_dir(root, job, attempt)

    def test_relative_work_root_exposes_usable_child_paths(self):
        root = Path(os.path.relpath(self.root))
        worker = (
            "import os, pathlib\n"
            "for name in ('LM_ATTEMPT_DIR', 'ROBOT_CHILD_PGIDS_FILE'):\n"
            "    assert pathlib.Path(os.environ[name]).is_absolute()\n"
            "assert pathlib.Path(os.environ['LM_ATTEMPT_DIR']).samefile('.')\n"
        )
        winners = batch.run_local_pool_batch(
            root, [("relative", 1, [sys.executable, "-B", "-c", worker])],
            concurrency=1, timeout_s=5, nightly_lock_path=self.root / "no.lock",
        )
        self.assertIn("relative", winners)

    def test_allocate_and_submit_share_fingerprint_fields(self):
        payload = {"job_id": "job", "attempt_id": 1, "exit_code": 0}
        tail = json.dumps({"summary": payload, "sha256": batch.compute_summary_sha256(payload)})
        responses = [
            {"task_id": "t", "worker_addr": "w", "ticket_id": "k"},
            {"exit_code": 0, "stdout_tail": tail},
        ]
        with patch.object(batch.subprocess, "run", side_effect=[
            subprocess.CompletedProcess([], 0, json.dumps(r)) for r in responses
        ]) as run:
            batch.run_lm_cluster_attempt(
                Path(os.path.relpath(self.root)), "job", 1, "/bin/example", ["a b"], ["client"],
                nightly_lock_path=self.root / "no.lock", domain_id=41, timeout_s=17,
            )
        allocate, submit = [c.args[0][2:] for c in run.call_args_list]
        expected = {
            "--command": "/bin/example", "--args-json": '["a b"]',
            "--timeout-s": "17", "--ros-domain-id": "41",
            "--attempt-work-dir": str(self.root.resolve() / "job" / "attempt_1"),
        }
        for argv in (allocate, submit):
            fields = dict(zip(argv[::2], argv[1::2]))
            self.assertEqual({key: fields[key] for key in expected}, expected)

    def test_remote_rejects_invalid_results_even_with_matching_digest(self):
        valid = {"job_id": "remote", "attempt_id": 1, "exit_code": 0}
        for i, (changes, state, rc) in enumerate([
            ({"exit_code": 1}, "SUCCEEDED", 0),
            ({"exit_code": False}, "SUCCEEDED", 0),
            ({"attempt_id": "1"}, "SUCCEEDED", 0),
            ({"attempt_id": True}, "SUCCEEDED", 0),
            ({}, "FAILED", 0),
            ({}, "SUCCEEDED", False),
        ]):
            root = self.root / str(i)
            summary = {**valid, **changes}
            tail = json.dumps({"summary": summary, "sha256": batch.compute_summary_sha256(summary)})
            responses = [
                {"task_id": "t", "worker_addr": "w", "ticket_id": "k"},
                {"state": state, "exit_code": rc, "stdout_tail": tail},
            ]
            with self.subTest(i=i), patch.object(batch.subprocess, "run", side_effect=[
                subprocess.CompletedProcess([], 0, json.dumps(r)) for r in responses
            ]):
                with self.assertRaises((ValueError, RuntimeError)):
                    batch.run_lm_cluster_attempt(root, "remote", 1, "run", [], ["client"],
                                                 nightly_lock_path=self.root / "no.lock")
                self.assertFalse(os.path.lexists(root / "remote" / "COMMITTED"))

    def test_lm_cluster_stub_allocate_submit_query_and_sha256_check(self):
        work_root = self.root / "remote_work"
        work_root.mkdir()
        stub = self.root / "mtls_stub.py"
        stub.write_text(
            "import hashlib, json, sys\n"
            "sub = sys.argv[1]\n"
            "args = dict(zip(sys.argv[2::2], sys.argv[3::2]))\n"
            "if sub == 'allocate':\n"
            "    print(json.dumps({'task_id': 't-1', 'worker_addr': 'w1:9000', 'ticket_id': 'tk-1'}))\n"
            "elif sub == 'submit':\n"
            "    print(json.dumps({'state': 'RUNNING', 'task_id': args['--task-id']}))\n"
            "elif sub == 'query-attempt':\n"
            "    summary = {'job_id': args['--job-id'], 'attempt_id': int(args['--attempt-id']), 'exit_code': 0}\n"
            "    sha = hashlib.sha256(json.dumps(summary, sort_keys=True, separators=(',', ':')).encode()).hexdigest()\n"
            "    if args['--job-id'] == 'bad_sha':\n"
            "        sha = '0' * 64\n"
            "    tail = json.dumps({'summary': summary, 'sha256': sha})\n"
            "    print(json.dumps({'state': 'SUCCEEDED', 'result': {'exit_code': 0, 'stdout_tail': tail, 'exec_ms': 12}}))\n",
            encoding="utf-8",
        )
        committed = batch.run_lm_cluster_attempt(
            work_root,
            "remote_job",
            1,
            "run_shard.sh",
            ["--fast"],
            [sys.executable, "-B", str(stub)],
            domain_id=42,
            nightly_lock_path=self.root / "nonexistent.lock",
            poll_interval_s=0.01,
        )
        self.assertEqual(committed, work_root / "remote_job" / "attempt_1")
        self.assertEqual(batch._read_committed(work_root / "remote_job"), committed)

        with self.assertRaises(ValueError):
            batch.run_lm_cluster_attempt(
                work_root,
                "bad_sha",
                1,
                "run_shard.sh",
                [],
                [sys.executable, "-B", str(stub)],
                domain_id=43,
                nightly_lock_path=self.root / "nonexistent.lock",
                poll_interval_s=0.01,
            )
        self.assertFalse((work_root / "bad_sha" / "COMMITTED").exists())

    def test_nightly_lock_held_rejects_immediately_without_blocking(self):
        import fcntl

        lock_file = self.root / ".robot-nightly.lock"
        lock_file.touch()
        fd = os.open(lock_file, os.O_RDWR)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            with self.assertRaises(batch.NightlyLockHeldError):
                batch.run_local_pool_batch(
                    self.root / "w1",
                    [("job_1", 1, [sys.executable, "-c", "pass"])],
                    nightly_lock_path=lock_file,
                )
            with self.assertRaises(batch.NightlyLockHeldError):
                batch.run_lm_cluster_attempt(
                    self.root / "w2",
                    "job_2",
                    1,
                    "true",
                    [],
                    [sys.executable, "-c", "pass"],
                    nightly_lock_path=lock_file,
                )
        finally:
            fcntl.flock(fd, fcntl.LOCK_UN)
            os.close(fd)

    def test_timeout_reaps_setsid_detached_child_before_releasing_domain_lease(self):
        lease_dir = self.root / "timeout_leases"
        work_root = self.root / "timeout_work"
        work_root.mkdir()
        detached_pid_file = self.root / "detached.pid"
        child_code = (
            "import signal, time\n"
            "signal.signal(signal.SIGTERM, signal.SIG_IGN)\n"
            "time.sleep(60)\n"
        )
        parent_code = (
            "import os, pathlib, signal, subprocess, sys, time\n"
            "signal.signal(signal.SIGTERM, signal.SIG_IGN)\n"
            f"child = subprocess.Popen([sys.executable, '-B', '-c', {child_code!r}], start_new_session=True)\n"
            "pgid = os.getpgid(child.pid)\n"
            "with open(os.environ['ROBOT_CHILD_PGIDS_FILE'], 'a', encoding='utf-8') as f:\n"
            "    f.write(f'{pgid}\\n')\n"
            "    f.flush()\n"
            f"pathlib.Path({str(detached_pid_file)!r}).write_text(f'{{child.pid}} {{pgid}}\\n', encoding='utf-8')\n"
            "time.sleep(60)\n"
        )

        observed = {
            "release_called": False,
            "alive_at_release": None,
            "exhausted_while_alive": False,
            "reacquired_domain": None,
            "alive_at_reacquire": None,
        }
        real_release = batch.DomainIdAllocator.release

        def checked_release(alloc_self, domain):
            observed["release_called"] = True
            if detached_pid_file.exists():
                _, pgid_s = detached_pid_file.read_text(encoding="utf-8").strip().split()
                observed["alive_at_release"] = batch._pgid_alive(int(pgid_s))
            return real_release(alloc_self, domain)

        def probe_reacquire():
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline and not detached_pid_file.exists():
                time.sleep(0.01)
            if not detached_pid_file.exists():
                return
            _, pgid_s = detached_pid_file.read_text(encoding="utf-8").strip().split()
            detached_pgid = int(pgid_s)
            probe_alloc = batch.DomainIdAllocator(220, 220, lease_dir=lease_dir)
            try:
                try:
                    probe_alloc.acquire()
                except batch.DomainExhaustedError:
                    observed["exhausted_while_alive"] = batch._pgid_alive(detached_pgid)
                reacquire_deadline = time.monotonic() + 10.0
                while time.monotonic() < reacquire_deadline:
                    try:
                        d = probe_alloc.acquire()
                        observed["reacquired_domain"] = d
                        observed["alive_at_reacquire"] = batch._pgid_alive(detached_pgid)
                        return
                    except batch.DomainExhaustedError:
                        time.sleep(0.01)
            finally:
                probe_alloc.close()

        probe_thread = threading.Thread(target=probe_reacquire, daemon=True)
        probe_thread.start()
        try:
            with patch.object(batch.DomainIdAllocator, "release", checked_release):
                winners = batch.run_local_pool_batch(
                    work_root,
                    [("timeout_job", 1, [sys.executable, "-B", "-c", parent_code])],
                    concurrency=1,
                    timeout_s=0.3,
                    nightly_lock_path=self.root / "nonexistent.lock",
                    domain_min=220,
                    domain_max=220,
                    domain_lease_dir=lease_dir,
                )
        finally:
            probe_thread.join(timeout=10.0)
            if detached_pid_file.exists():
                _, pgid_s = detached_pid_file.read_text(encoding="utf-8").strip().split()
                try:
                    os.killpg(int(pgid_s), signal.SIGKILL)
                except OSError:
                    pass

        self.assertEqual(winners, {})
        self.assertTrue(detached_pid_file.exists())
        self.assertTrue(observed["release_called"])
        self.assertFalse(observed["alive_at_release"])
        self.assertTrue(observed["exhausted_while_alive"])
        self.assertEqual(observed["reacquired_domain"], 220)
        self.assertFalse(observed["alive_at_reacquire"])

    def test_timeout_sigterm_grace_allows_trap_to_reap_detached_child(self):
        lease_dir = self.root / "grace_leases"
        work_root = self.root / "grace_work"
        work_root.mkdir()
        detached_pid_file = self.root / "grace_detached.pid"
        trap_marker = self.root / "trap_ran"
        child_code = "import time; time.sleep(60)\n"
        parent_code = (
            "import os, pathlib, signal, subprocess, sys, time\n"
            f"child = subprocess.Popen([sys.executable, '-B', '-c', {child_code!r}], start_new_session=True)\n"
            "pgid = os.getpgid(child.pid)\n"
            f"pathlib.Path({str(detached_pid_file)!r}).write_text(f'{{child.pid}} {{pgid}}\\n', encoding='utf-8')\n"
            "def on_term(_signum, _frame):\n"
            "    try:\n"
            "        os.killpg(pgid, signal.SIGTERM)\n"
            "    except OSError:\n"
            "        pass\n"
            "    child.wait(timeout=5)\n"
            f"    pathlib.Path({str(trap_marker)!r}).write_text('ok', encoding='utf-8')\n"
            "    sys.exit(143)\n"
            "signal.signal(signal.SIGTERM, on_term)\n"
            "time.sleep(60)\n"
        )

        alive_at_release = {"value": None}
        real_release = batch.DomainIdAllocator.release

        def checked_release(alloc_self, domain):
            if detached_pid_file.exists():
                _, pgid_s = detached_pid_file.read_text(encoding="utf-8").strip().split()
                alive_at_release["value"] = batch._pgid_alive(int(pgid_s))
            return real_release(alloc_self, domain)

        try:
            with patch.object(batch.DomainIdAllocator, "release", checked_release):
                winners = batch.run_local_pool_batch(
                    work_root,
                    [("grace_job", 1, [sys.executable, "-B", "-c", parent_code])],
                    concurrency=1,
                    timeout_s=0.3,
                    nightly_lock_path=self.root / "nonexistent.lock",
                    domain_min=220,
                    domain_max=220,
                    domain_lease_dir=lease_dir,
                )
        finally:
            if detached_pid_file.exists():
                _, pgid_s = detached_pid_file.read_text(encoding="utf-8").strip().split()
                try:
                    os.killpg(int(pgid_s), signal.SIGKILL)
                except OSError:
                    pass

        self.assertEqual(winners, {})
        self.assertTrue(trap_marker.exists())
        self.assertFalse(alive_at_release["value"])
        alloc = batch.DomainIdAllocator(220, 220, lease_dir=lease_dir)
        self.addCleanup(alloc.close)
        self.assertEqual(alloc.acquire(), 220)
