"""Reading and writing config files: line ends, BOM and modes are kept,
writes are atomic."""
import fnmatch
import glob as _glob
import os
import shutil
import tempfile

# batch: the files the commands so far changed, not written yet (real path
# -> data); reading goes through it, so each command sees the ones before
OVERLAY = None


def in_etc(path):
    """'/etc/...' as the system names it, inside CONFCTL_ETC when that is set
    (tests, chroots: the default files of the applications move with it)."""
    top = os.environ.get("CONFCTL_ETC")
    if top and top != "/etc" and (path == "/etc" or path.startswith("/etc/")):
        return top + path[4:]
    return path


def _key(path):
    return os.path.realpath(os.path.expanduser(path))


def read_text(path):
    """-> (text with \\n line ends, original data)"""
    if OVERLAY is not None and _key(path) in OVERLAY:
        data = OVERLAY[_key(path)]
    else:
        with open(path, encoding="utf-8", newline="") as f:
            data = f.read()
    return data.lstrip("\ufeff").replace("\r\n", "\n"), data


def exists(path):
    return (OVERLAY is not None and _key(path) in OVERLAY) or os.path.exists(path)


def isfile(path):
    return (OVERLAY is not None and _key(path) in OVERLAY) or os.path.isfile(path)


def isdir(path):
    if os.path.isdir(path):
        return True
    d = _key(path) + os.sep
    return OVERLAY is not None and any(k.startswith(d) for k in OVERLAY)


def glob(pattern):
    """glob.glob, with the files a batch made so far."""
    out = _glob.glob(pattern)
    if OVERLAY is not None:
        real = _key(pattern)
        out += [k for k in OVERLAY if fnmatch.fnmatch(k, real) and not os.path.exists(k)]
    return out


def listdir(path):
    out = os.listdir(path) if os.path.isdir(path) else []
    if OVERLAY is not None:
        d = _key(path)
        out += [os.path.basename(k) for k in OVERLAY
                if os.path.dirname(k) == d and os.path.basename(k) not in out]
    return out


def restore_style(new, data, keep_trailing=True):
    """Give regenerated text the original file's BOM, line endings and
    number of trailing newlines (fmt: always exactly one)."""
    if data:
        body = data.lstrip("\ufeff").replace("\r\n", "\n")
        trailing = len(body) - len(body.rstrip("\n")) if keep_trailing else 1
        new = new.rstrip("\n") + "\n" * trailing
        if "\r\n" in data:
            new = new.replace("\n", "\r\n")
        if data.startswith("\ufeff"):
            new = "\ufeff" + new
    return new


def backup_path(path, suffix):
    """Where -iSUFFIX keeps the old file, as in sed: FILE + SUFFIX, or SUFFIX
    with every * replaced by the file name (relative to the file's directory)."""
    if "*" not in suffix:
        return path + suffix
    return os.path.join(os.path.dirname(path),
                        suffix.replace("*", os.path.basename(path)))


def _copy_xattrs(src, dst):
    """Extended attributes of src onto dst: the SELinux label, ACLs, ...
    Those that cannot be set (no privilege, no support) are left out."""
    if not hasattr(os, "listxattr"):
        return
    try:
        names = os.listxattr(src)
    except OSError:
        return
    for name in names:
        try:
            os.setxattr(dst, name, os.getxattr(src, name))
        except OSError:
            pass


def _keep_owner(st, dst):
    """Give dst the owner and group of st; False when that is not allowed."""
    try:
        os.chown(dst, st.st_uid, st.st_gid)
        return True
    except PermissionError:
        return os.stat(dst).st_uid == st.st_uid and os.stat(dst).st_gid == st.st_gid
    except OSError:
        return False


def _fsync_dir(d):
    try:
        fd = os.open(d, os.O_RDONLY)
    except OSError:
        return
    try:
        os.fsync(fd)
    except OSError:
        pass
    finally:
        os.close(fd)


def write_in_place(path, text):
    """Overwrite the file itself: its inode, owner, links and attributes stay;
    not atomic (a crash can leave it half written)."""
    with open(path, "r+", encoding="utf-8", newline="") as f:
        f.write(text)
        f.truncate()
        f.flush()
        os.fsync(f.fileno())


def write_atomic(path, text, private, backup):
    """Write `text` to `path` through a new file renamed over it, so readers
    see the old or the new file, never half of it.  Mode, owner, group and
    extended attributes (SELinux label, ACLs) are kept, and the data is on
    disk before the rename.  A file with hard links, or one whose owner this
    user cannot give a new file, is overwritten in place instead (as vim
    does), so the links and the owner stay.  -> 'atomic' or 'in place'."""
    path = os.path.realpath(path)
    d = os.path.dirname(path)
    os.makedirs(d, exist_ok=True)
    st = os.stat(path) if os.path.exists(path) else None
    if backup and st is not None:
        bak = backup_path(path, backup)
        os.makedirs(os.path.dirname(bak) or ".", exist_ok=True)
        shutil.copy2(path, bak)
        _keep_owner(st, bak)
    if st is not None and st.st_nlink > 1:
        write_in_place(path, text)
        return "in place"
    fd, tmp = tempfile.mkstemp(dir=d, prefix=".confctl-")
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="") as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
        if st is None:
            os.chmod(tmp, 0o600 if private else 0o644)
        else:
            os.chmod(tmp, st.st_mode & 0o7777)
            _copy_xattrs(path, tmp)
            if not _keep_owner(st, tmp):    # not root: keep the owner by
                os.unlink(tmp)              # writing the file itself
                write_in_place(path, text)
                return "in place"
            os.chmod(tmp, st.st_mode & 0o7777)      # chown clears set-id bits
        os.replace(tmp, path)
        _fsync_dir(d)
        return "atomic"
    except BaseException:
        if os.path.exists(tmp):
            os.unlink(tmp)
        raise
