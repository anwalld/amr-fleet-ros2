"""Sharded headless simulation batch runner with atomic per-job COMMITTED publication.

Pure Python standard library only. Supports:
- Exclusive ROS_DOMAIN_ID allocation in [20, 220]
- Isolated <work_root>/<job_id>/attempt_<n>/ directories
- Atomic relative COMMITTED symlink + parent dir fsync (first valid attempt wins)
- Nightly lock (~/.robot-nightly.lock) non-blocking flock guard
- local-pool backend (KEEP_ROS_DOMAIN_ID=1 + PGID-only cleanup)
- lm-cluster backend (external mTLS client for monitor_system Allocate/Submit/QueryAttempt)
"""

from concurrent.futures import ThreadPoolExecutor, as_completed
import errno
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import stat
import subprocess
import tempfile
import threading
import time
from typing import Any, Callable, Dict, List, Optional, Sequence, Tuple


_COMMITTED = "COMMITTED"
_ATTEMPT_NAME = re.compile(r"attempt_[1-9][0-9]*")
_JOB_NAME = re.compile(r"[A-Za-z0-9_.-]+")
_DOMAIN_MIN = 20
_DOMAIN_MAX = 220


class NightlyLockHeldError(RuntimeError):
    """Raised immediately (retryable) when the formal nightly flock is held."""


class DomainExhaustedError(RuntimeError):
    """Raised when no ROS_DOMAIN_ID is available in the configured pool."""


def _sync_dir(path: Path) -> None:
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def _attempt_directory(job_dir: Path, attempt_name: str) -> Path:
    if not _ATTEMPT_NAME.fullmatch(attempt_name):
        raise ValueError(f"Invalid attempt directory name: {attempt_name!r}")

    attempt_dir = job_dir / attempt_name
    if not stat.S_ISDIR(attempt_dir.lstat().st_mode):
        raise NotADirectoryError(errno.ENOTDIR, os.strerror(errno.ENOTDIR), attempt_dir)
    return attempt_dir


def _publish_commit(job_dir: Path, attempt_name: str) -> None:
    """Publish a caller-validated, durable and immutable attempt.

    The exclusive link creation raises FileExistsError for a competing
    publisher. If directory sync fails, the link remains visible and the
    caller receives the sync error.
    """
    _attempt_directory(job_dir, attempt_name)
    os.symlink(attempt_name, job_dir / _COMMITTED)
    _sync_dir(job_dir)


def _read_committed(job_dir: Path) -> Path:
    """Return the direct attempt named by COMMITTED without confirming durability."""
    attempt_name = os.readlink(job_dir / _COMMITTED)
    return _attempt_directory(job_dir, attempt_name)


def check_nightly_lock_available(lock_path: Optional[Path] = None) -> None:
    """Verify ~/.robot-nightly.lock is not held; never block or steal the lock."""
    target = lock_path if lock_path is not None else (Path.home() / ".robot-nightly.lock")
    if not target.exists():
        return
    fd = os.open(target, os.O_RDONLY)
    try:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise NightlyLockHeldError(
                f"formal nightly lock is held ({target}); rejecting shard immediately"
            ) from exc
        finally:
            try:
                fcntl.flock(fd, fcntl.LOCK_UN)
            except OSError:
                pass
    finally:
        os.close(fd)


class DomainIdAllocator:
    """Thread-safe and cross-process exclusive ROS_DOMAIN_ID allocator in [20, 220]."""

    def __init__(
        self,
        min_id: int = _DOMAIN_MIN,
        max_id: int = _DOMAIN_MAX,
        *,
        lease_dir: Optional[Path] = None,
    ) -> None:
        if min_id < _DOMAIN_MIN or max_id > _DOMAIN_MAX or min_id > max_id:
            raise ValueError(f"domain range must lie within [{_DOMAIN_MIN}, {_DOMAIN_MAX}]")
        self._min_id = min_id
        self._max_id = max_id
        self._lock = threading.Lock()
        self._in_use: Dict[int, int] = {}
        env_dir = os.environ.get("ROBOT_CLUSTER_DOMAIN_LEASE_DIR", "").strip()
        if lease_dir is not None:
            self._lease_dir = Path(lease_dir)
        elif env_dir:
            self._lease_dir = Path(env_dir)
        else:
            self._lease_dir = Path(tempfile.gettempdir()) / "robot_cluster_sim_domains"

    def acquire(self) -> int:
        with self._lock:
            self._lease_dir.mkdir(parents=True, exist_ok=True)
            for domain in range(self._min_id, self._max_id + 1):
                if domain in self._in_use:
                    continue
                lock_path = self._lease_dir / f"domain_{domain}.lock"
                fd = os.open(
                    lock_path,
                    os.O_CREAT | os.O_RDWR | getattr(os, "O_CLOEXEC", 0),
                    0o644,
                )
                try:
                    fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                except OSError:
                    os.close(fd)
                    continue
                self._in_use[domain] = fd
                return domain
            raise DomainExhaustedError("no available ROS_DOMAIN_ID in pool")

    def release(self, domain: int) -> None:
        with self._lock:
            fd = self._in_use.pop(domain, None)
            if fd is not None:
                try:
                    fcntl.flock(fd, fcntl.LOCK_UN)
                except OSError:
                    pass
                finally:
                    os.close(fd)

    def close(self) -> None:
        with self._lock:
            domains = list(self._in_use.keys())
        for domain in domains:
            self.release(domain)


def write_summary_durable(attempt_dir: Path, payload: Dict[str, Any]) -> Path:
    """Persist summary.json with file + directory fsync."""
    summary_path = attempt_dir / "summary.json"
    encoded = json.dumps(payload, sort_keys=True, separators=(",", ":")) + "\n"
    fd = os.open(summary_path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
    try:
        remaining = memoryview(encoded.encode("utf-8"))
        while remaining:
            written = os.write(fd, remaining)
            if written == 0:
                raise OSError(errno.EIO, "short write to summary.json")
            remaining = remaining[written:]
        os.fsync(fd)
    finally:
        os.close(fd)
    _sync_dir(attempt_dir)
    return summary_path


def validate_summary_file(
    attempt_dir: Path,
    *,
    expected_job_id: Optional[str] = None,
    expected_attempt_id: Optional[int] = None,
    expected_exit_code: Optional[int] = None,
    sync: bool = False,
) -> Dict[str, Any]:
    """Validate summary.json schema, types, and identity reconciliation before committing."""
    summary_path = attempt_dir / "summary.json"
    if not stat.S_ISREG(summary_path.lstat().st_mode):
        raise ValueError("summary.json must be a regular file")
    with summary_path.open("r", encoding="utf-8") as stream:
        data = json.load(stream)
        _validate_summary(data, expected_job_id, expected_attempt_id, expected_exit_code)
        if sync:
            os.fsync(stream.fileno())
    return data


def _validate_summary(
    data: Any,
    expected_job_id: Optional[str],
    expected_attempt_id: Optional[int],
    expected_exit_code: Optional[int],
) -> None:
    if not isinstance(data, dict):
        raise ValueError("summary.json must be a JSON object")
    for required in ("job_id", "attempt_id", "exit_code"):
        if required not in data:
            raise ValueError(f"summary.json missing required field: {required}")
    if not isinstance(data["job_id"], str) or not data["job_id"]:
        raise ValueError("summary.json job_id must be a non-empty string")
    if type(data["attempt_id"]) is not int or data["attempt_id"] < 1:
        raise ValueError("summary.json attempt_id must be a positive int")
    if type(data["exit_code"]) is not int:
        raise ValueError("summary.json exit_code must be an int")
    if expected_job_id is not None and data["job_id"] != expected_job_id:
        raise ValueError(
            f"summary.json job_id mismatch: got {data['job_id']!r}, expected {expected_job_id!r}"
        )
    if expected_attempt_id is not None and data["attempt_id"] != expected_attempt_id:
        raise ValueError(
            f"summary.json attempt_id mismatch: got {data['attempt_id']!r}, expected {expected_attempt_id!r}"
        )
    if expected_exit_code is not None and data["exit_code"] != expected_exit_code:
        raise ValueError(
            f"summary.json exit_code mismatch: got {data['exit_code']!r}, expected {expected_exit_code!r}"
        )


def _prepare_attempt_dir(work_root: Path, job_id: str, attempt_id: int) -> Tuple[Path, str, Path]:
    if job_id in (".", "..") or not _JOB_NAME.fullmatch(job_id):
        raise ValueError(f"Invalid job_id: {job_id!r}")
    if type(attempt_id) is not int or attempt_id < 1:
        raise ValueError(f"Invalid attempt_id: {attempt_id}")
    attempt_name = f"attempt_{attempt_id}"
    job_dir = work_root / job_id
    job_dir.mkdir(parents=True, exist_ok=True)
    if not stat.S_ISDIR(job_dir.lstat().st_mode):
        raise ValueError("job directory must not be a symbolic link")
    attempt_dir = job_dir / attempt_name
    attempt_dir.mkdir(parents=False, exist_ok=False)
    return job_dir, attempt_name, attempt_dir


def _read_recorded_pgids(pgids_file: Optional[Path]) -> List[int]:
    if pgids_file is None or not pgids_file.exists():
        return []
    pgids: List[int] = []
    seen = set()
    try:
        content = pgids_file.read_text(encoding="utf-8", errors="ignore")
    except OSError:
        return []
    for line in content.splitlines():
        raw = line.strip()
        if not raw:
            continue
        try:
            pgid = int(raw)
        except ValueError:
            continue
        if pgid > 0 and pgid not in seen:
            seen.add(pgid)
            pgids.append(pgid)
    return pgids


def _pgid_alive(pgid: int) -> bool:
    if pgid <= 0:
        return False
    try:
        os.kill(-pgid, 0)
        return True
    except ProcessLookupError:
        return False
    except OSError as exc:
        if exc.errno == errno.ESRCH:
            return False
        return True


def _signal_pgid(pgid: int, sig: int) -> None:
    if pgid <= 0:
        return
    try:
        os.killpg(pgid, sig)
    except (ProcessLookupError, OSError):
        pass


def _collect_tracked_pgids(outer_pgid: int, pgids_file: Optional[Path]) -> List[int]:
    pgids: List[int] = []
    if outer_pgid > 0:
        pgids.append(outer_pgid)
    for pgid in _read_recorded_pgids(pgids_file):
        if pgid not in pgids:
            pgids.append(pgid)
    return pgids


def _wait_pgids_dead(
    outer_pgid: int,
    pgids_file: Optional[Path],
    *,
    timeout_s: float,
    poll_interval_s: float = 0.02,
    proc: Optional[subprocess.Popen] = None,
    resignal: Optional[int] = None,
) -> bool:
    deadline = time.monotonic() + max(0.0, timeout_s)
    while True:
        pgids = _collect_tracked_pgids(outer_pgid, pgids_file)
        alive = [g for g in pgids if _pgid_alive(g)]
        if not alive and (proc is None or proc.poll() is not None):
            return True
        if time.monotonic() >= deadline:
            return False
        if resignal is not None:
            for g in alive:
                _signal_pgid(g, resignal)
        time.sleep(poll_interval_s)


def _reap_process_tree(
    proc: subprocess.Popen,
    pgids_file: Optional[Path],
    *,
    term_grace_s: float = 1.0,
    child_term_grace_s: float = 0.2,
    kill_wait_s: float = 10.0,
) -> None:
    """Terminate outer PGID and all recorded detached PGIDs, waiting until all exit."""
    outer_pgid = proc.pid
    proc.poll()
    tracked = _collect_tracked_pgids(outer_pgid, pgids_file)
    if proc.poll() is not None and not any(_pgid_alive(g) for g in tracked):
        return

    # 1. Send SIGTERM to outer PGID first so EXIT/TERM traps (e.g. run_acceptance_baseline.sh)
    #    get a short grace period to cleanly stop stack and case PGIDs.
    if _pgid_alive(outer_pgid):
        _signal_pgid(outer_pgid, signal.SIGTERM)
        deadline = time.monotonic() + max(0.0, term_grace_s)
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                break
            time.sleep(0.02)

    # 2. If any recorded detached PGIDs remain alive after outer exit/grace,
    #    give them a brief SIGTERM grace before SIGKILL.
    extra_pgids = [
        g for g in _read_recorded_pgids(pgids_file) if g != outer_pgid and _pgid_alive(g)
    ]
    if extra_pgids:
        for g in extra_pgids:
            _signal_pgid(g, signal.SIGTERM)
        deadline = time.monotonic() + max(0.0, child_term_grace_s)
        while time.monotonic() < deadline:
            if not any(_pgid_alive(g) for g in extra_pgids):
                break
            time.sleep(0.02)

    # 3. SIGKILL outer PGID and every recorded detached PGID.
    for g in _collect_tracked_pgids(outer_pgid, pgids_file):
        _signal_pgid(g, signal.SIGKILL)

    # 4. Reap direct child so it does not stay a zombie keeping outer_pgid alive
    #    or pinning its detached children as unreaped zombies.
    try:
        proc.wait(timeout=kill_wait_s)
    except subprocess.TimeoutExpired:
        pass

    # 5. Re-read recorded PGIDs and poll os.kill(-pgid, 0) until all tracked PGIDs exit.
    _wait_pgids_dead(
        outer_pgid,
        pgids_file,
        timeout_s=kill_wait_s,
        poll_interval_s=0.02,
        proc=proc,
        resignal=signal.SIGKILL,
    )


def _kill_process_group(pid: int) -> None:
    if not _pgid_alive(pid):
        return
    _signal_pgid(pid, signal.SIGTERM)
    time.sleep(0.05)
    _signal_pgid(pid, signal.SIGKILL)
    _wait_pgids_dead(pid, None, timeout_s=2.0, resignal=signal.SIGKILL)


def run_local_pool_batch(
    work_root: Path,
    jobs: Sequence[Tuple[str, int, Sequence[str]]],
    *,
    concurrency: int = 2,
    timeout_s: float = 300.0,
    nightly_lock_path: Optional[Path] = None,
    domain_min: int = _DOMAIN_MIN,
    domain_max: int = _DOMAIN_MAX,
    domain_lease_dir: Optional[Path] = None,
) -> Dict[str, Path]:
    """Run jobs concurrently in isolated local process groups and atomically publish winners."""
    check_nightly_lock_available(nightly_lock_path)
    allocator = DomainIdAllocator(domain_min, domain_max, lease_dir=domain_lease_dir)

    def _run_one(job_id: str, attempt_id: int, cmd: Sequence[str]) -> Tuple[str, Optional[Path]]:
        check_nightly_lock_available(nightly_lock_path)
        domain = allocator.acquire()
        try:
            job_dir, attempt_name, attempt_dir = _prepare_attempt_dir(work_root, job_id, attempt_id)
            child_pgids_file = attempt_dir / ".robot_child_pgids"
            env = os.environ.copy()
            env["KEEP_ROS_DOMAIN_ID"] = "1"
            env["ROS_DOMAIN_ID"] = str(domain)
            env["LM_ATTEMPT_DIR"] = str(attempt_dir.resolve())
            env["ROBOT_CHILD_PGIDS_FILE"] = str(child_pgids_file.resolve())
            proc = subprocess.Popen(
                list(cmd),
                cwd=str(attempt_dir),
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                start_new_session=True,
                text=True,
            )
            try:
                stdout, stderr = proc.communicate(timeout=timeout_s)
                rc = proc.returncode
            except subprocess.TimeoutExpired:
                _reap_process_tree(proc, child_pgids_file)
                try:
                    proc.communicate(timeout=1.0)
                except subprocess.TimeoutExpired:
                    pass
                return job_id, None
            finally:
                _reap_process_tree(proc, child_pgids_file)

            summary_path = attempt_dir / "summary.json"
            if rc != 0:
                return job_id, None
            if not os.path.lexists(summary_path):
                write_summary_durable(
                    attempt_dir,
                    {
                        "job_id": job_id,
                        "attempt_id": attempt_id,
                        "exit_code": rc,
                        "ros_domain_id": domain,
                        "stdout_tail": stdout[-4096:],
                        "stderr_tail": stderr[-1024:],
                    },
                )
            else:
                try:
                    validate_summary_file(
                        attempt_dir,
                        expected_job_id=job_id,
                        expected_attempt_id=attempt_id,
                        expected_exit_code=0,
                        sync=True,
                    )
                except (ValueError, OSError, json.JSONDecodeError):
                    return job_id, None
                _sync_dir(attempt_dir)

            try:
                _publish_commit(job_dir, attempt_name)
            except FileExistsError:
                pass
            return job_id, _read_committed(job_dir)
        finally:
            allocator.release(domain)

    winners: Dict[str, Path] = {}
    with ThreadPoolExecutor(max_workers=max(1, concurrency)) as pool:
        futures = [pool.submit(_run_one, jid, aid, cmd) for jid, aid, cmd in jobs]
        for fut in as_completed(futures):
            job_id, committed = fut.result()
            if committed is not None:
                winners[job_id] = committed
    return winners


def compute_summary_sha256(payload: Dict[str, Any]) -> str:
    canonical = json.dumps(payload, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(canonical).hexdigest()


def run_lm_cluster_attempt(
    work_root: Path,
    job_id: str,
    attempt_id: int,
    command: str,
    args: Sequence[str],
    mtls_client_cmd: Sequence[str],
    *,
    domain_id: int = _DOMAIN_MIN,
    timeout_s: int = 300,
    nightly_lock_path: Optional[Path] = None,
    poll_interval_s: float = 0.05,
    max_polls: int = 20,
) -> Path:
    """Dispatch one shard to monitor_system via external mTLS client (Allocate/Submit/QueryAttempt).

    Verifies compact JSON + SHA-256 from TaskResult.stdout_tail and atomically commits locally.
    """
    check_nightly_lock_available(nightly_lock_path)
    if domain_id < _DOMAIN_MIN or domain_id > _DOMAIN_MAX:
        raise ValueError(f"domain_id out of range [{_DOMAIN_MIN}, {_DOMAIN_MAX}]: {domain_id}")

    job_dir, attempt_name, attempt_dir = _prepare_attempt_dir(work_root, job_id, attempt_id)

    def _invoke(sub_args: Sequence[str]) -> Dict[str, Any]:
        proc = subprocess.run(
            list(mtls_client_cmd) + list(sub_args),
            capture_output=True,
            text=True,
            timeout=timeout_s,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(
                f"mTLS client failed (rc={proc.returncode}): {proc.stderr.strip() or proc.stdout.strip()}"
            )
        return json.loads(proc.stdout)

    # The Manager requires the Worker task fingerprint at allocation time.
    # Give the mTLS adapter exactly the fields it will submit to the Worker.
    task_args = [
        "--job-id", job_id,
        "--attempt-id", str(attempt_id),
        "--ros-domain-id", str(domain_id),
        "--attempt-work-dir", str(attempt_dir.resolve()),
        "--timeout-s", str(timeout_s),
        "--command", command,
        "--args-json", json.dumps(list(args)),
    ]
    alloc = _invoke(["allocate", *task_args])
    task_id = str(alloc["task_id"])
    worker_addr = str(alloc["worker_addr"])
    ticket_id = str(alloc["ticket_id"])

    submit_resp = _invoke([
        "submit", "--task-id", task_id, "--worker-addr", worker_addr,
        "--ticket-id", ticket_id, *task_args,
    ])

    result = submit_resp
    if submit_resp.get("state") in ("RUNNING", "PENDING"):
        for _ in range(max_polls):
            time.sleep(poll_interval_s)
            q = _invoke(
                [
                    "query-attempt",
                    "--job-id", job_id,
                    "--attempt-id", str(attempt_id),
                    "--task-id", task_id,
                ]
            )
            if q.get("state") == "SUCCEEDED":
                result = q["result"]
                break
            if q.get("state") in ("FAILED", "FROZEN"):
                raise RuntimeError(f"remote attempt ended in state {q.get('state')}")
        else:
            raise TimeoutError(f"remote attempt {job_id}/{attempt_id} timed out polling")
    elif submit_resp.get("state") not in (None, "SUCCEEDED"):
        raise RuntimeError(f"remote attempt ended in state {submit_resp.get('state')}")

    exit_code = result.get("exit_code")
    if type(exit_code) is not int or exit_code != 0:
        raise RuntimeError(f"remote attempt failed with exit_code={exit_code}")

    envelope = json.loads(result["stdout_tail"])
    summary = envelope["summary"]
    expected_sha = envelope["sha256"]
    actual_sha = compute_summary_sha256(summary)
    if actual_sha != expected_sha:
        raise ValueError(f"remote summary sha256 mismatch: expected {expected_sha}, got {actual_sha}")

    _validate_summary(summary, job_id, attempt_id, 0)

    write_summary_durable(attempt_dir, summary)
    try:
        _publish_commit(job_dir, attempt_name)
    except FileExistsError:
        pass
    return _read_committed(job_dir)
