#!/usr/bin/env python

"""Script to download and extract tools

This script will download and extract required tools into the current directory.
Tools list is obtained from package/package_esp32_index.template.json file.
"""

from __future__ import print_function

__author__ = "Ivan Grokhotkov"
__version__ = "2015"

import os
import shutil
import errno
import os.path
import hashlib
import json
import logging
import platform
import sys
import tarfile
import zipfile
import re
import time
import argparse
import threading

try:
    from concurrent.futures import ThreadPoolExecutor, as_completed
except ImportError:
    ThreadPoolExecutor = None
    as_completed = None

# Initialize start_time globally
start_time = -1

if sys.version_info[0] == 3:
    from http.client import HTTPException
    from urllib.error import URLError
    from urllib.request import urlretrieve
    from urllib.request import urlopen

    unicode = lambda s: str(s)  # noqa: E731
else:
    # Not Python 3 - today, it is most likely to be Python 2
    from httplib import HTTPException
    from urllib import urlretrieve
    from urllib import urlopen
    from urllib2 import URLError

if "Windows" in platform.system():
    import requests

# determine if application is a script file or frozen exe
if getattr(sys, "frozen", False):
    current_dir = os.path.dirname(os.path.realpath(unicode(sys.executable)))
elif __file__:
    current_dir = os.path.dirname(os.path.realpath(unicode(__file__)))

dist_dir = current_dir + "/dist/"
verbose = False
_tls = threading.local()


def log(message):
    """Print a complete status line, tagged with the current tool when set."""
    label = getattr(_tls, "tool", None)
    if label:
        print("[{0}] {1}".format(label, message))
    else:
        print(message)


def is_safe_archive_path(path):
    # Check for absolute paths (both Unix and Windows style)
    if path.startswith("/") or (len(path) > 1 and path[1] == ":" and path[2] in "\\/"):
        raise ValueError(f"Absolute path not allowed: {path}")

    # Normalize the path to handle any path separators
    normalized_path = os.path.normpath(path)

    # Check for directory traversal attempts using normalized path
    if ".." in normalized_path.split(os.sep):
        raise ValueError(f"Directory traversal not allowed: {path}")

    # Additional check for paths that would escape the target directory
    if normalized_path.startswith(".."):
        raise ValueError(f"Path would escape target directory: {path}")

    # Check for any remaining directory traversal patterns in the original path
    # This catches cases that might not be normalized properly
    path_parts = path.replace("\\", "/").split("/")
    if ".." in path_parts:
        raise ValueError(f"Directory traversal not allowed: {path}")

    return True


def safe_tar_extract(tar_file, destination):
    # Validate all paths before extraction
    for member in tar_file.getmembers():
        is_safe_archive_path(member.name)

    # If all paths are safe, proceed with extraction
    tar_file.extractall(destination, filter="tar")


def safe_zip_extract(zip_file, destination):
    # Validate all paths before extraction
    for name in zip_file.namelist():
        is_safe_archive_path(name)

    # If all paths are safe, proceed with extraction
    zip_file.extractall(destination)


def sha256sum(filename, blocksize=65536):
    hash = hashlib.sha256()
    with open(filename, "rb") as f:
        for block in iter(lambda: f.read(blocksize), b""):
            hash.update(block)
    return hash.hexdigest()


def mkdir_p(path):
    try:
        os.makedirs(path)
    except OSError as exc:
        if exc.errno != errno.EEXIST or not os.path.isdir(path):
            raise


def is_archive_metadata_path(name):
    """True for AppleDouble, __MACOSX, and other non-content archive entries."""
    if not name:
        return True
    parts = name.replace("\\", "/").split("/")
    if parts[0] in ("__MACOSX", "pax_global_header"):
        return True
    return any(part.startswith("._") for part in parts)


def archive_root_dir(member_names):
    """Return the top-level directory inside an archive, ignoring metadata entries."""
    roots = set()
    for name in member_names:
        if is_archive_metadata_path(name):
            continue
        name = name.rstrip("/")
        if not name:
            continue
        roots.add(name.split("/")[0])

    if len(roots) == 1:
        return roots.pop()

    non_meta = [r for r in roots if not r.startswith(".")]
    if len(non_meta) == 1:
        return non_meta[0]

    for name in member_names:
        if is_archive_metadata_path(name):
            continue
        name = name.rstrip("/")
        if name:
            return name.split("/")[0]
    return ""


def format_time(seconds):
    minutes, seconds = divmod(seconds, 60)
    return "{:02}:{:05.2f}".format(int(minutes), seconds)


def _format_download_progress(active):
    """One status line for every download currently in flight."""
    now = time.time()
    downloaded = 0
    total = 0
    totals_known = True
    speed = 0.0
    for got, size, started in active.values():
        elapsed = now - started
        if size > 0:
            shown = got if got < size else size
            downloaded += shown
            total += size
            if elapsed > 0:
                speed += shown / elapsed
        else:
            totals_known = False
            downloaded += got
            if elapsed > 0:
                speed += got / elapsed

    count = len(active)
    label = "file" if count == 1 else "files"
    got_mb = downloaded / 1024.0 / 1024.0
    speed_mb = speed / 1024.0 / 1024.0
    if totals_known and total > 0:
        percent = min((downloaded / float(total)) * 100.0, 100.0)
        total_mb = total / 1024.0 / 1024.0
        left_mb = (total - downloaded) / 1024.0 / 1024.0
        return "Downloading {0} {1}: {2:.1f}% - {3:.1f}/{4:.1f} MB - {5:.1f} MB left - {6:.2f} MB/s".format(
            count, label, percent, got_mb, total_mb, left_mb, speed_mb
        )
    return "Downloading {0} {1}: {2:.1f} MB - {3:.2f} MB/s".format(count, label, got_mb, speed_mb)


def _clear_download_progress(name):
    clear_progress = getattr(sys.stdout, "clear_progress", None)
    if clear_progress is not None:
        clear_progress(name)


def _emit_download_progress(downloaded_size, total_size, start_time):
    # Parallel installs share one status line. Per-file carriage returns would overwrite each other.
    note_progress = getattr(sys.stdout, "note_progress", None)
    if note_progress is not None:
        note_progress(getattr(_tls, "tool", None), downloaded_size, total_size, start_time)
        return

    time_elapsed = time.time() - start_time
    current_speed = downloaded_size / time_elapsed if time_elapsed > 0 else 0

    if sys.stdout.isatty():
        if total_size > 0:
            percent_complete = min((downloaded_size / total_size) * 100, 100)
            sys.stdout.write(
                f"\rDownloading... {percent_complete:.2f}% - {downloaded_size / 1024 / 1024:.2f} MB downloaded - Elapsed Time: {format_time(time_elapsed)} - Speed: {current_speed / 1024 / 1024:.2f} MB/s"  # noqa: E501
            )
        else:
            sys.stdout.write(
                f"\rDownloading... {downloaded_size / 1024 / 1024:.2f} MB downloaded - Elapsed Time: {format_time(time_elapsed)} - Speed: {current_speed / 1024 / 1024:.2f} MB/s"  # noqa: E501
            )
        sys.stdout.flush()


def report_progress(block_count, block_size, total_size, start_time):
    _emit_download_progress(block_count * block_size, total_size, start_time)


def print_verification_progress(total_files, i, t1):
    if sys.stdout.isatty():
        sys.stdout.write(f"\rElapsed time {format_time(time.time() - t1)}")
        sys.stdout.flush()


def verify_files(filename, destination, rename_to):
    # Set the path of the extracted directory
    extracted_dir_path = destination
    t1 = time.time()
    if filename.endswith(".zip"):
        try:
            archive = zipfile.ZipFile(filename, "r")
            file_list = archive.namelist()
        except zipfile.BadZipFile:
            if verbose:
                log("Verification failed; aborted in {0}".format(format_time(time.time() - t1)))
            return False
    elif filename.endswith(".tar.gz"):
        try:
            archive = tarfile.open(filename, "r:gz")
            file_list = archive.getnames()
        except tarfile.ReadError:
            if verbose:
                log("Verification failed; aborted in {0}".format(format_time(time.time() - t1)))
            return False
    elif filename.endswith(".tar.xz"):
        try:
            archive = tarfile.open(filename, "r:xz")
            file_list = archive.getnames()
        except tarfile.ReadError:
            if verbose:
                log("Verification failed; aborted in {0}".format(format_time(time.time() - t1)))
            return False
    else:
        raise NotImplementedError("Unsupported archive type")

    try:
        first_dir = archive_root_dir(file_list)
        entries_to_verify = [f for f in file_list if not is_archive_metadata_path(f)]
        total_files = len(entries_to_verify)
        for i, zipped_file in enumerate(entries_to_verify, 1):
            local_path = os.path.join(extracted_dir_path, zipped_file.replace(first_dir, rename_to, 1))
            if not os.path.exists(local_path):
                if verbose:
                    log("Missing {0} on location: {1}".format(zipped_file, extracted_dir_path))
                    log("Verification failed; aborted in {0}".format(format_time(time.time() - t1)))
                return False
            print_verification_progress(total_files, i, t1)
    except Exception as e:
        log("Error: {0}".format(e))
        return False

    if verbose:
        log("Verification passed; completed in {0}".format(format_time(time.time() - t1)))

    return True


def installed_tool_dir(destination, checksum):
    """Return an extracted tool directory whose ``.package_checksum`` matches."""
    try:
        names = os.listdir(destination)
    except OSError:
        return None
    for name in names:
        checksum_path = os.path.join(destination, name, ".package_checksum")
        if not os.path.isfile(checksum_path):
            continue
        try:
            with open(checksum_path, "r") as f:
                current = f.read()
        except OSError as e:
            logging.warning("Could not read package checksum %s: %s", checksum_path, e)
            continue
        if current == checksum:
            return name
    return None


def should_skip_install_verification(destination, checksum, force_download, force_extract):
    """True when that checksum is already installed.

    Used only with ``--skip-verify`` (CI cache restore). Dist archives are not
    required. A missing or mismatched ``.package_checksum`` is a new install
    and must still be hashed and verified.
    """
    if force_download or force_extract:
        return False
    return installed_tool_dir(destination, checksum) is not None


def is_latest_version(destination, dirname, rename_to, cfile, checksum):
    current_version = None
    expected_version = None

    try:
        expected_version = checksum
        with open(os.path.join(destination, rename_to, ".package_checksum"), "r") as f:
            current_version = f.read()

        if verbose:
            log("Tool: {0}".format(rename_to))
            log("Current version: {0}".format(current_version))
            log("Expected version: {0}".format(expected_version))

        if current_version and current_version == expected_version:
            if verbose:
                log("Latest version already installed. Skipping extraction")
            return True

        if verbose:
            log("New version detected")

    except Exception as e:
        if verbose:
            log("Failed to verify version for {0}: {1}".format(rename_to, e))

    return False


def unpack(filename, destination, force_extract, checksum):  # noqa: C901
    sys_name = platform.system()
    dirname = ""
    cfile = None  # Compressed file
    file_is_corrupted = False
    if not force_extract:
        log("Verify archive")

    try:
        if filename.endswith("tar.gz"):
            if tarfile.is_tarfile(filename):
                cfile = tarfile.open(filename, "r:gz")
                dirname = archive_root_dir(cfile.getnames())
            else:
                log("File corrupted")
                file_is_corrupted = True
        elif filename.endswith("tar.xz"):
            if tarfile.is_tarfile(filename):
                cfile = tarfile.open(filename, "r:xz")
                dirname = archive_root_dir(cfile.getnames())
            else:
                log("File corrupted")
                file_is_corrupted = True
        elif filename.endswith("zip"):
            if zipfile.is_zipfile(filename):
                cfile = zipfile.ZipFile(filename)
                dirname = archive_root_dir(cfile.namelist())
            else:
                log("File corrupted")
                file_is_corrupted = True
        else:
            raise NotImplementedError("Unsupported archive type")
    except EOFError:
        log("File corrupted or incomplete")
        cfile = None
        file_is_corrupted = True
    except ValueError as e:
        log("Security validation failed: {0}".format(e))
        cfile = None
        file_is_corrupted = True

    if file_is_corrupted:
        corrupted_filename = filename + ".corrupted"
        os.rename(filename, corrupted_filename)
        if verbose:
            log("Renaming corrupted archive to {0}".format(corrupted_filename))
        return False

    # A little trick to rename tool directories so they don't contain version number
    match = re.match(r"^([a-z][^\-]*\-*)+", dirname)
    rename_to = match.group(0).strip("-") if match else dirname
    if rename_to == dirname and dirname.startswith("esp32-arduino-libs-"):
        rename_to = "esp32-arduino-libs"
    elif rename_to == dirname and dirname.startswith("esptool-"):
        rename_to = "esptool"

    if not force_extract:
        if is_latest_version(destination, dirname, rename_to, cfile, checksum):
            if verify_files(filename, destination, rename_to):
                log("Files ok. Skipping extraction")
                return True
        log("Extracting archive")
    else:
        log("Forcing extraction")

    if os.path.isdir(os.path.join(destination, rename_to)):
        log("Removing existing {0}".format(rename_to))
        shutil.rmtree(os.path.join(destination, rename_to), ignore_errors=True)

    if filename.endswith("tar.gz"):
        if not cfile:
            cfile = tarfile.open(filename, "r:gz")
        safe_tar_extract(cfile, destination)
    elif filename.endswith("tar.xz"):
        if not cfile:
            cfile = tarfile.open(filename, "r:xz")
        safe_tar_extract(cfile, destination)
    elif filename.endswith("zip"):
        if not cfile:
            cfile = zipfile.ZipFile(filename)
        safe_zip_extract(cfile, destination)
    else:
        raise NotImplementedError("Unsupported archive type")

    if rename_to != dirname:
        log("Renaming {0} to {1}".format(dirname, rename_to))
        shutil.move(dirname, rename_to)

    # Add execute permission to esptool on non-Windows platforms
    if rename_to.startswith("esptool") and "CYGWIN_NT" not in sys_name and "Windows" not in sys_name:
        st = os.stat(os.path.join(destination, rename_to, "esptool"))
        os.chmod(os.path.join(destination, rename_to, "esptool"), st.st_mode | 0o111)

    with open(os.path.join(destination, rename_to, ".package_checksum"), "w") as f:
        f.write(checksum)

    # Newly extracted packages are always member-checked, even if --skip-verify.
    if verify_files(filename, destination, rename_to):
        log("Files extracted successfully")
        return True
    else:
        log("Failed to extract files")
        return False


def download_file_with_progress(url, filename, start_time):
    import ssl
    import contextlib

    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    with contextlib.closing(urlopen(url, context=ctx)) as fp:
        total_size = int(fp.getheader("Content-Length", fp.getheader("Content-length", "0")))
        block_count = 0
        block_size = 1024 * 8
        block = fp.read(block_size)
        if block:
            with open(filename, "wb") as out_file:
                out_file.write(block)
                block_count += 1
                report_progress(block_count, block_size, total_size, start_time)
                while True:
                    block = fp.read(block_size)
                    if not block:
                        break
                    out_file.write(block)
                    block_count += 1
                    report_progress(block_count, block_size, total_size, start_time)
        else:
            raise Exception("Non-existing file or connection error")


def _replace_file(src, dst):
    if hasattr(os, "replace"):
        os.replace(src, dst)
    else:
        if os.path.isfile(dst):
            os.remove(dst)
        os.rename(src, dst)


def download_file(url, filename):
    import ssl
    import contextlib

    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    tmp_filename = filename + ".part"
    attempts = 3
    for attempt in range(1, attempts + 1):
        try:
            with contextlib.closing(urlopen(url, timeout=60, context=ctx)) as fp:
                block_size = 1024 * 8
                block = fp.read(block_size)
                if block:
                    with open(tmp_filename, "wb") as out_file:
                        out_file.write(block)
                        while True:
                            block = fp.read(block_size)
                            if not block:
                                break
                            out_file.write(block)
                    _replace_file(tmp_filename, filename)
                    return
                raise Exception("Non-existing file or connection error")
        except (URLError, HTTPException, OSError) as exc:
            if os.path.isfile(tmp_filename):
                os.remove(tmp_filename)
            if attempt == attempts:
                raise
            log("Download error ({0}), retrying ({1}/{2})...".format(exc, attempt, attempts - 1))
            time.sleep(2 * attempt)


def download_file_requests(url, filename):
    import contextlib

    tmp_filename = filename + ".part"
    attempts = 3
    for attempt in range(1, attempts + 1):
        try:
            with contextlib.closing(requests.get(url, timeout=60, stream=True)) as r:
                r.raise_for_status()
                with open(tmp_filename, "wb") as f:
                    for chunk in r.iter_content(chunk_size=1024 * 8):
                        if chunk:
                            f.write(chunk)
                _replace_file(tmp_filename, filename)
                return
        except (requests.RequestException, OSError) as exc:
            if os.path.isfile(tmp_filename):
                os.remove(tmp_filename)
            if attempt == attempts:
                raise
            log("Download error ({0}), retrying ({1}/{2})...".format(exc, attempt, attempts - 1))
            time.sleep(2 * attempt)


def get_tool(tool, force_download, force_extract, skip_verify=False):
    sys_name = platform.system()
    archive_name = tool["archiveFileName"]
    checksum = tool["checksum"][8:]
    local_path = dist_dir + archive_name
    url = tool["url"]
    start_time = time.time()
    previous_label = getattr(_tls, "tool", None)
    _tls.tool = archive_name
    try:
        return _get_tool(
            tool,
            force_download,
            force_extract,
            skip_verify,
            sys_name,
            archive_name,
            checksum,
            local_path,
            url,
            start_time,
        )
    finally:
        _tls.tool = previous_label


def _get_tool(
    tool, force_download, force_extract, skip_verify, sys_name, archive_name, checksum, local_path, url, start_time
):
    if skip_verify and should_skip_install_verification(".", checksum, force_download, force_extract):
        log("Already installed. Skipping verification")
        sys.stdout.flush()
        return True
    if not os.path.isfile(local_path) or force_download:
        if verbose:
            log("Downloading to '{0}'".format(local_path))
        else:
            log("Downloading")
        sys.stdout.flush()
        try:
            if "CYGWIN_NT" in sys_name:
                import ssl

                ctx = ssl.create_default_context()
                ctx.check_hostname = False
                ctx.verify_mode = ssl.CERT_NONE
                urlretrieve(url, local_path, report_progress, context=ctx)
            elif "Windows" in sys_name:
                download_file_requests(url, local_path)
            else:
                is_ci = os.environ.get("GITHUB_WORKSPACE")
                if is_ci:
                    download_file(url, local_path)
                else:
                    try:
                        urlretrieve(url, local_path, report_progress)
                    except:  # noqa: E722
                        download_file_with_progress(url, local_path, start_time)
                    _clear_download_progress(archive_name)
                    log("Download done")
        finally:
            _clear_download_progress(archive_name)
    else:
        log("Already downloaded")
        sys.stdout.flush()

    if sha256sum(local_path) != checksum:
        log("Checksum mismatch")
        return False

    return unpack(local_path, ".", force_extract, checksum)


def clean_dist(tools_to_download):
    """Remove files from dist/ that are not required by the current tools list."""
    if not os.path.isdir(dist_dir):
        print("dist/ directory does not exist, nothing to clean.")
        return

    required_archives = {tool["archiveFileName"] for tool in tools_to_download}
    removed = 0
    for entry in os.listdir(dist_dir):
        if entry in required_archives:
            continue
        full_path = os.path.join(dist_dir, entry)
        if os.path.isfile(full_path):
            if verbose:
                print(f"Removing unused archive: {entry}")
            else:
                print(f"Removing {entry}")
            os.remove(full_path)
            removed += 1

    if removed:
        print(f"\nCleaned {removed} unused file(s) from dist/")
    else:
        print("\ndist/ is already clean, no unused files found.")


def load_tools_list(filename, platform):
    with open(filename, "r") as f:
        tools_info = json.load(f)["packages"][0]["tools"]
    tools_to_download = []
    for t in tools_info:
        if platform == "x86_64-mingw32":
            if "i686-mingw32" not in [p["host"] for p in t["systems"]]:
                raise Exception("Windows x64 requires both i686-mingw32 and x86_64-mingw32 tools")

        tool_platform = [p for p in t["systems"] if p["host"] == platform]
        if len(tool_platform) == 0:
            # Fallback to x86 on Apple ARM
            if platform == "arm64-apple-darwin":
                tool_platform = [p for p in t["systems"] if p["host"] == "x86_64-apple-darwin"]
                if len(tool_platform) == 0:
                    continue
            # Fallback to 32bit on 64bit x86 Windows
            elif platform == "x86_64-mingw32":
                tool_platform = [p for p in t["systems"] if p["host"] == "i686-mingw32"]
                if len(tool_platform) == 0:
                    continue
            else:
                if verbose:
                    print(f"Tool {t['name']} is not available for platform {platform}")
                continue
        tools_to_download.append(tool_platform[0])
    return tools_to_download


def identify_platform():
    arduino_platform_names = {
        "Darwin": {32: "i386-apple-darwin", 64: "x86_64-apple-darwin"},
        "DarwinARM": {32: "arm64-apple-darwin", 64: "arm64-apple-darwin"},
        "Linux": {32: "i686-pc-linux-gnu", 64: "x86_64-pc-linux-gnu"},
        "LinuxARM": {32: "arm-linux-gnueabihf", 64: "aarch64-linux-gnu"},
        "Windows": {32: "i686-mingw32", 64: "x86_64-mingw32"},
    }
    bits = 32
    if sys.maxsize > 2**32:
        bits = 64
    sys_name = platform.system()
    sys_platform = platform.platform()
    if "Darwin" in sys_name and (sys_platform.find("arm") > 0 or sys_platform.find("arm64") > 0):
        sys_name = "DarwinARM"
    if "Linux" in sys_name and (sys_platform.find("arm") > 0 or sys_platform.find("aarch64") > 0):
        sys_name = "LinuxARM"
    if "CYGWIN_NT" in sys_name:
        sys_name = "Windows"
    print("System: %s, Bits: %d, Info: %s" % (sys_name, bits, sys_platform))
    return arduino_platform_names[sys_name][bits]


def default_job_count():
    try:
        cpu = os.cpu_count() or 4
    except AttributeError:
        cpu = 4
    return max(1, min(8, cpu))


def resolve_job_count(n_tools, requested=None):
    if n_tools <= 0:
        return 1
    if requested is None:
        requested = default_job_count()
    jobs = int(requested)
    if jobs < 1:
        raise ValueError("jobs must be >= 1")
    return max(1, min(jobs, n_tools))


class _LockedStdio(object):
    def __init__(self, stream):
        self._stream = stream
        self._lock = threading.Lock()
        self._active = {}
        self._progress_width = 0
        self._last_draw = 0.0
        # print() writes the text and the newline separately. A progress redraw
        # between those writes would carriage-return over the unfinished line.
        self._line_open = False
        isatty = getattr(stream, "isatty", None)
        self._show_progress = bool(isatty()) if isatty is not None else False

    def write(self, data):
        with self._lock:
            if not data:
                return 0
            if self._progress_width and not self._line_open:
                self._stream.write("\r" + (" " * self._progress_width) + "\r")
                self._progress_width = 0
            result = self._stream.write(data)
            self._line_open = not data.endswith("\n")
            if not self._line_open:
                self._draw_progress_locked()
            return result

    def flush(self):
        with self._lock:
            return self._stream.flush()

    def isatty(self):
        # Keep per-file "\r" updates off. Parallel progress goes through note_progress.
        return False

    def note_progress(self, name, downloaded, total, start):
        if not self._show_progress or not name:
            return
        with self._lock:
            first_seen = name not in self._active
            self._active[name] = (downloaded, total, start)
            if self._line_open:
                return
            now = time.time()
            # Terminal writes are slow; keep the shared line near 10 Hz.
            if not first_seen and (now - self._last_draw) < 0.1:
                return
            self._last_draw = now
            self._draw_progress_locked()

    def clear_progress(self, name):
        if not self._show_progress:
            return
        with self._lock:
            if name not in self._active:
                return
            self._active.pop(name, None)
            if self._line_open:
                return
            self._last_draw = time.time()
            self._draw_progress_locked()

    def _draw_progress_locked(self):
        if not self._active:
            if self._progress_width:
                self._stream.write("\r" + (" " * self._progress_width) + "\r")
                self._stream.flush()
                self._progress_width = 0
            return
        text = _format_download_progress(self._active)
        width = max(len(text), self._progress_width)
        self._stream.write("\r" + text + (" " * (width - len(text))))
        self._stream.flush()
        self._progress_width = width

    def __getattr__(self, name):
        return getattr(self._stream, name)


def _install_tool_with_retry(tool, force_download, force_extract, skip_verify):
    archive_name = tool["archiveFileName"]
    previous_label = getattr(_tls, "tool", None)
    _tls.tool = archive_name
    try:
        if get_tool(tool, force_download, force_extract, skip_verify):
            return None
        if verbose:
            log("Corrupted. Re-downloading")
        if get_tool(tool, True, force_extract, skip_verify):
            return None
        log("Corrupted, and re-downloading did not help")
        return archive_name
    finally:
        _tls.tool = previous_label


def install_tools(tools_to_download, force_download, force_extract, skip_verify, jobs, is_test=False):
    """Download, verify, and extract each tool. Returns a list of failed archive names."""
    if is_test:
        for tool in tools_to_download:
            print("Would install: {0}".format(tool["archiveFileName"]))
        return []

    jobs = resolve_job_count(len(tools_to_download), jobs)
    print("\nDownloading and extracting tools ({0} job{1})...".format(jobs, "" if jobs == 1 else "s"))

    if jobs == 1 or ThreadPoolExecutor is None:
        if jobs > 1 and ThreadPoolExecutor is None:
            print("concurrent.futures not available; installing serially")
        failed = []
        for tool in tools_to_download:
            name = _install_tool_with_retry(tool, force_download, force_extract, skip_verify)
            if name:
                failed.append(name)
        return failed

    old_out, old_err = sys.stdout, sys.stderr
    sys.stdout = _LockedStdio(old_out)
    sys.stderr = _LockedStdio(old_err)
    failed = []
    try:
        with ThreadPoolExecutor(max_workers=jobs) as pool:
            futures = [
                pool.submit(_install_tool_with_retry, tool, force_download, force_extract, skip_verify)
                for tool in tools_to_download
            ]
            for fut in as_completed(futures):
                name = fut.result()
                if name:
                    failed.append(name)
    finally:
        sys.stdout = old_out
        sys.stderr = old_err
    return failed


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Download and extract tools")

    parser.add_argument("-v", "--verbose", action="store_true", required=False, help="Print verbose output")

    parser.add_argument("-d", "--force-download", action="store_true", required=False, help="Force download of tools")

    parser.add_argument("-e", "--force-extract", action="store_true", required=False, help="Force extraction of tools")

    parser.add_argument(
        "-f", "--force-all", action="store_true", required=False, help="Force download and extraction of tools"
    )

    parser.add_argument(
        "-c",
        "--clean-unused",
        action="store_true",
        required=False,
        help="Remove files from the dist/ folder that are not required by the current tools list",
    )

    parser.add_argument(
        "-s",
        "--skip-verify",
        action="store_true",
        required=False,
        help=(
            "Skip archive hashing and member checks when .package_checksum "
            "already matches (for CI cache restores without dist/)"
        ),
    )

    parser.add_argument(
        "-j",
        "--jobs",
        type=int,
        default=None,
        metavar="N",
        help="Install tools in parallel (default: min(8, CPU count))",
    )

    parser.add_argument("-t", "--test", action="store_true", required=False, help=argparse.SUPPRESS)

    args = parser.parse_args()

    verbose = args.verbose
    force_download = args.force_download
    force_extract = args.force_extract
    force_all = args.force_all
    should_clean_unused = args.clean_unused
    skip_verify = args.skip_verify
    is_test = args.test
    jobs = args.jobs

    # Set current directory to the script location
    if getattr(sys, "frozen", False):
        os.chdir(os.path.dirname(sys.executable))
    else:
        os.chdir(os.path.dirname(os.path.abspath(__file__)))

    if jobs is not None and jobs < 1:
        print("error: --jobs must be >= 1", file=sys.stderr)
        sys.exit(2)

    if is_test and (force_download or force_extract or force_all):
        print("Cannot combine test (-t) and forced execution (-d | -e | -f)")
        parser.print_help(sys.stderr)
        sys.exit(1)

    if is_test:
        print("Test run!")

    if force_all:
        force_download = True
        force_extract = True

    identified_platform = identify_platform()
    print("Platform: {0}".format(identified_platform))
    tools_to_download = load_tools_list(
        current_dir + "/../package/package_esp32_index.template.json", identified_platform
    )
    mkdir_p(dist_dir)

    failed = install_tools(tools_to_download, force_download, force_extract, skip_verify, jobs, is_test)
    if failed:
        sys.exit(1)

    if should_clean_unused:
        print("\nCleaning unused files from dist/...")
        clean_dist(tools_to_download)

    print("\nPlatform Tools Installed")
