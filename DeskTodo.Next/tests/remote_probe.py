"""Local-only FTP/SFTP smoke test. Optional test dependencies: pyftpdlib and asyncssh."""
import asyncio
import json
import logging
import os
from pathlib import Path
import sys
import tempfile
import threading

import asyncssh
from pyftpdlib.authorizers import DummyAuthorizer
from pyftpdlib.handlers import FTPHandler
from pyftpdlib.servers import FTPServer

RELEASE = Path(os.environ.get("DESKTODO_RELEASE_DIR", r"D:\DeskTodo-Tests\build\Release"))
WORKER = RELEASE.resolve() / "Widgets/RustyFiles/desk-network.exe"
HOST = "127.0.0.1"
USER = "fixture"
PASSWORD = "test-only-432"


class TestServer(asyncssh.SSHServer):
    def begin_auth(self, username):
        return True

    def password_auth_supported(self):
        return True

    def validate_password(self, username, password):
        return username == USER and password == PASSWORD


async def exercise(root, scheme, port):
    remote = root / scheme
    local = root / "client"
    local.mkdir(exist_ok=True)
    filename = f"{scheme}-sample.txt"
    content = b"desk-todo-local-test"
    (remote / filename).write_bytes(content)
    upload = local / f"{scheme}-upload.txt"
    upload.write_bytes(b"upload")
    home = root / "test-profile"
    env = dict(os.environ, USERPROFILE=str(home), HOME=str(home))
    env.update(TEMP=str(root), TMP=str(root))
    child = await asyncio.create_subprocess_exec(
        WORKER, stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, env=env, cwd=root
    )
    url = f"{scheme}://{USER}@{HOST}:{port}/"

    async def call(op, *args):
        msg = [op, url, PASSWORD, *args]
        child.stdin.write((json.dumps(msg) + "\n").encode())
        await child.stdin.drain()
        reply = await asyncio.wait_for(child.stdout.readline(), 25)
        return json.loads(reply)

    try:
        listing = await call("list")
        assert listing[0] == "entries" and any(r[0] == filename for r in listing[1]), listing
        print("PASS", scheme, "directory listing")
        reply = await call("get", filename, str(local))
        assert reply == ["done"] and (local / filename).read_bytes() == content, reply
        print("PASS", scheme, "download content")
        reply = await call("get", filename, str(local))
        assert reply[0] == "error" and (local / filename).read_bytes() == content, reply
        print("PASS", scheme, "refuses local overwrite")
        reply = await call("put", str(upload))
        assert reply == ["done"] and (remote / upload.name).read_bytes() == b"upload", reply
        print("PASS", scheme, "upload content")
        reply = await call("put", str(upload))
        assert reply[0] == "error", reply
        print("PASS", scheme, "refuses existing remote name")
    finally:
        child.stdin.close()
        await asyncio.wait_for(child.wait(), 10)


async def main():
    logging.disable(logging.INFO)
    base = Path(os.environ.get("DESKTODO_TEST_ROOT", r"D:\DeskTodo-Tests"))
    if (not base.is_absolute() or base.drive.lower() != "d:"
            or base.resolve().drive.lower() != "d:"
            or any(p.is_symlink() or p.is_junction() for p in (base, *base.parents))):
        raise ValueError("Use an absolute test path on D without redirection")
    base.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=base) as tmp:
        root = Path(tmp)
        (root / "ftp").mkdir()
        (root / "sftp").mkdir()
        ssh = root / "test-profile/.ssh"
        ssh.mkdir(parents=True)
        auth = DummyAuthorizer()
        auth.add_user(USER, PASSWORD, str(root / "ftp"), perm="elrw")
        FTPHandler.authorizer = auth
        ftp = FTPServer((HOST, 0), FTPHandler)
        thread = threading.Thread(target=ftp.serve_forever, args=(0.2,), daemon=True)
        thread.start()
        try:
            await exercise(root, "ftp", ftp.socket.getsockname()[1])
        finally:
            ftp.close_all()
            thread.join(2)
        key = asyncssh.generate_private_key("ssh-ed25519")
        async with asyncssh.listen(
            HOST, 0, server_factory=TestServer, server_host_keys=[key],
            sftp_factory=lambda chan: asyncssh.SFTPServer(chan, chroot=str(root / "sftp"))
        ) as server:
            port = server.get_port()
            (ssh / "known_hosts").write_bytes(f"[{HOST}]:{port} ".encode() + key.export_public_key())
            await exercise(root, "sftp", port)


if __name__ == "__main__":
    asyncio.run(main())
