"""Disposable native Cr issuer test. Only the authenticating device is virtual.
No external URL, host configuration or preexisting DB is accepted.
"""
import argparse
import base64
import datetime
import fcntl
import hashlib
import hmac
import json
import os
from pathlib import Path
import secrets
import select
import socket
import subprocess
import sys
import tempfile
import termios
import time
import uuid
from contextlib import ExitStack

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, ed25519
from cryptography.hazmat.primitives.ciphers.aead import AESGCM


def b64(data):
    return base64.b64encode(data).decode()


def url(data):
    return base64.urlsafe_b64encode(data).decode().rstrip("=")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def certificate(ca=None, client=False):
    key = ec.generate_private_key(ec.SECP256R1())
    name = x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME, "ca" if ca is None else "device" if client else "issuer")])
    now = datetime.datetime.now(datetime.timezone.utc)
    builder = (x509.CertificateBuilder().subject_name(name).public_key(key.public_key())
               .issuer_name(ca[0].subject if ca else name).serial_number(x509.random_serial_number())
               .not_valid_before(now-datetime.timedelta(minutes=1)).not_valid_after(now+datetime.timedelta(hours=1))
               .add_extension(x509.BasicConstraints(ca=not ca, path_length=None), True))
    if ca:
        kind = x509.ExtendedKeyUsageOID.CLIENT_AUTH if client else x509.ExtendedKeyUsageOID.SERVER_AUTH
        builder = builder.add_extension(x509.ExtendedKeyUsage([kind]), False)
        if not client:
            builder = builder.add_extension(x509.SubjectAlternativeName([x509.DNSName("cr.example.test")]), False)
    return builder.sign(ca[1] if ca else key, hashes.SHA256()), key


def write_tls(folder, ca, client):
    cert, key = certificate(ca, client)
    pem = serialization.Encoding.PEM
    (folder/"ca.pem").write_bytes(ca[0].public_bytes(pem))
    (folder/"cert.pem").write_bytes(cert.public_bytes(pem))
    (folder/"key.pem").write_bytes(key.private_bytes(pem, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
    return cert.fingerprint(hashes.SHA256()).hex()


def approval(args, root, cleanup):
    pg = args.pg
    pg_env = dict(HOME=str(root), PATH="/usr/bin:/bin", LC_ALL="C")
    if args.pg_lib:
        pg_env["LD_LIBRARY_PATH"] = str(args.pg_lib)

    def run(command, env, data=None):
        result = subprocess.run(command, env=env, cwd=root, input=data, capture_output=True, timeout=40)
        assert result.returncode == 0, Path(command[0]).name
        return result.stdout.strip()

    def sql(query):
        return run([pg/"psql", "-qAtX", "-v", "ON_ERROR_STOP=1", "-h", root, "-U", "test", "-d", "postgres"],
                   pg_env, query.encode())

    run([pg/"initdb", "-D", "pg", "-U", "test", "--encoding=UTF8", "--no-locale",
         "--no-sync", "--auth-local=trust", "--auth-host=reject"], pg_env)
    db = subprocess.Popen([pg/"postgres", "-D", "pg", "-h", "", "-k", root, "-c", "log_statement=none",
                           "-c", "log_min_error_statement=panic"], cwd=root, env=pg_env,
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def stop(process):
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=15)

    cleanup.callback(stop, db)
    for _ in range(150):
        if (root/".s.PGSQL.5432").is_socket():
            time.sleep(.15)
            break
        time.sleep(.1)
    assert sql("SELECT 1") == b"1"
    owner, org = str(uuid.uuid4()), str(uuid.uuid4())
    cred = url(os.urandom(32))
    rp = "cr.example.test"
    origin = "https://"+rp
    authority = ed25519.Ed25519PrivateKey.generate()
    raw = serialization.Encoding.Raw
    public = b64(authority.public_key().public_bytes(raw, serialization.PublicFormat.Raw))
    seed = authority.private_bytes(raw, serialization.PrivateFormat.Raw, serialization.NoEncryption())
    env = dict(HOME=str(root), PATH="/usr/bin:/bin", CERNERE_ENV="test", CERNERE_KEY_MODE="vault",
               DATABASE_URL="postgresql://test@/postgres?host="+str(root), REDIS_URL="redis://127.0.0.1:1",
               JWT_SECRET=secrets.token_hex(48), CERNERE_SECRET_KEY=secrets.token_hex(32), CERNERE_OIDC_MODE="off",
               FRONTEND_URL=origin, WEBAUTHN_RP_ID=rp, WEBAUTHN_ORIGINS=origin, CERNERE_PUBLIC_URL=origin,
               CERNERE_EX_SETTINGS_OWNER_ID=owner, CERNERE_EX_SETTINGS_ORG_ID=org,
               CERNERE_EX_SETTINGS_PIN=json.dumps(dict(site="lab", kid="test", public_key=public)),
               CERNERE_PASETO_KID="test", CERNERE_PASETO_PUBLIC_KEY=public,
               CERNERE_PASETO_SECRET_KEY=b64(seed), CERNERE_MIGRATIONS_SKIP="glab")
    migrate = [args.bin/"cernere-migrate", Path(__file__).resolve().parents[2]/"migrations"]
    kid = "test"
    if args.local:
        # Only the freshly initialized, disposable test root. Never use a host path.
        folder = root/"new-installation"
        folder.mkdir()
        for name in list(env):
            if name.startswith(("CERNERE_EX_", "CERNERE_PASETO_")) or name in (
                    "JWT_SECRET", "CERNERE_SECRET_KEY", "CERNERE_OIDC_MODE"):
                del env[name]
        env.update(CERNERE_KEY_MODE="local", CERNERE_KEY_DIR=str(folder))
        run(migrate, env)
        record = folder/"cernere-root-v1"
        baseline = digest(record.read_bytes())
        initial = hmac.digest(record.read_bytes()[:32], b"cernere/install/v1/paseto-ed25519", "sha256")
        key = ed25519.Ed25519PrivateKey.from_private_bytes(initial)
        public = b64(key.public_key().public_bytes(raw, serialization.PublicFormat.Raw))
        kid = "v1"
        env.update(CERNERE_EX_SETTINGS_OWNER_ID=owner, CERNERE_EX_SETTINGS_ORG_ID=org,
                   CERNERE_EX_SETTINGS_PIN=json.dumps(dict(site="lab", kid=kid, public_key=public)))
    else:
        run(migrate, env)
    device = ec.generate_private_key(ec.SECP256R1())
    point = device.public_key().public_numbers()
    cose = "a5010203262001215820"+format(point.x, "064x")+"225820"+format(point.y, "064x")
    sql(f"""INSERT INTO users(id,login,display_name,role,access_status) VALUES('{owner}','operator','Owner','admin','active');
        INSERT INTO organizations(id,name,slug,created_by) VALUES('{org}','Example','example','{owner}');
        INSERT INTO organization_members(organization_id,user_id,role) VALUES('{org}','{owner}','owner');
        INSERT INTO passkeys(id,user_id,credential_id,public_key) VALUES(gen_random_uuid(),'{owner}','{cred}',decode('{cose}','hex'));""")
    ca = certificate()
    server, client = root/"issuer", root/"client"
    server.mkdir()
    client.mkdir()
    image, password = "CERNERE_IMAGE", "DEMO_PASSWORD"
    pin = dict(site="lab", source="hq", owner=owner, org=org, kid=kid, public_key=public,
               allow={"cernere": {image: "image-id"}, "demo": {password: "secret"}})
    policy = dict(pin, origin=origin, rp=rp, credentialSha256=digest(cred.encode()),
                  serverSha256=write_tls(server, ca, False), clientSha256=write_tls(client, ca, True))
    for folder in (server, client):
        (folder/"policy.json").write_text(json.dumps(policy))
    (client/"issuer.sock").symlink_to(server/"issuer.sock")
    values = {"cernere": "sha256:"+secrets.token_hex(32), "demo": secrets.token_hex(30)}
    proofs = []
    previous = None

    def issue(code, mode="ok", revision=7):
        nonlocal previous
        key = image if code == "cernere" else password
        value = values[code]
        with subprocess.Popen([args.bin/"cernere-admin", "issue-private", server], cwd=root, env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            try:
                for _ in range(180):
                    if (server/"issuer.sock").is_socket() or proc.poll() is not None:
                        break
                    time.sleep(.05)
                assert (server/"issuer.sock").is_socket(), "issuer not ready"
                if mode == "no-tls":
                    with socket.socket(socket.AF_UNIX) as plain:
                        plain.connect(str(server/"issuer.sock"))
                        plain.sendall(b"no-tls\n")
                    assert not proc.communicate(timeout=8)[0] and proc.returncode != 0
                    return
                with ExitStack() as handles:
                    a, b = socket.socketpair()
                    a.settimeout(10)
                    handles.callback(a.close)
                    handles.callback(b.close)
                    master, slave = os.openpty()
                    handles.callback(os.close, master)
                    handles.callback(os.close, slave)

                    def foreground():
                        os.setsid()
                        fcntl.ioctl(slave, termios.TIOCSCTTY, 0)

                    cmd = [args.fixture, client, "device", code, key, str(revision)]
                    child = subprocess.Popen(cmd, cwd=root, env={"HOME": str(root)}, preexec_fn=foreground,
                                             pass_fds=(slave,), stdin=b, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                    b.close()
                    handles.callback(stop, child)
                    line = b""
                    while not line.endswith(b" > "):
                        assert select.select([master], [], [], 10)[0] and len(line)<1024
                        line += os.read(master, 1024)
                    assert not termios.tcgetattr(slave)[3] & termios.ECHO
                    os.write(master, (value+"\n").encode())
                    prompt = a.makefile("rb").readline()
                    if prompt:
                        fields = json.loads(prompt)
                        assert fields["origin"] == origin and value.encode() not in prompt
                        assert mode not in ("bad-cert", "no-owner", "wrong-service", "wrong-key")
                        if mode == "origin":
                            fields["origin"] = "https://wrong.example.test"
                        if mode == "revoked":
                            sql("UPDATE passkeys SET revoked_at=now()")
                        if mode == "policy-change":
                            (server/"policy.json").write_text(json.dumps(dict(policy, source="different")))
                        if mode == "epoch":
                            sql("UPDATE users SET auth_epoch=auth_epoch+1")
                        data = json.dumps(fields, separators=(",", ":")).encode()
                        auth = hashlib.sha256((rp if mode != "rp" else "wrong").encode()).digest()
                        auth += (b"\x01" if mode == "no-uv" else b"\x05")+bytes(4)
                        sig = device.sign(auth+hashlib.sha256(data).digest(), ec.ECDSA(hashes.SHA256()))
                        assertion = dict(id=cred, rawId=cred, type="public-key", response=dict(
                            clientDataJSON=url(data), authenticatorData=url(auth), signature=url(sig)))
                        a.sendall(json.dumps(previous if mode == "replay" else assertion).encode()+b"\n")
                        previous = assertion
                    else:
                        assert mode in ("bad-cert", "no-owner", "wrong-service", "wrong-key"), mode
                    out, err = child.communicate(timeout=10)
                    stdout, stderr = proc.communicate(timeout=10)
                    assert not stdout and not out and b"v4.public." not in err+stderr and value.encode() not in err+stderr
                    tty = b""
                    while select.select([master], [], [], .01)[0]:
                        tty += os.read(master, 8192)
                    assert value.encode() not in tty
                    if mode != "ok":
                        assert proc.returncode != 0 and child.returncode != 0 and b"v4.public." not in tty, mode
                        return
                    assert child.returncode == proc.returncode == 0
                    proof = next(x for x in tty.splitlines() if x.startswith(b"v4.public."))
                    proofs.append(proof)
                    return proof.decode()
            finally:
                stop(proc)

    issue("demo", "no-tls")
    original = (client/"policy.json").read_bytes()
    (client/"policy.json").write_text(json.dumps(dict(policy, serverSha256="0"*64)))
    issue("demo", "bad-cert")
    (client/"policy.json").write_bytes(original)
    (server/"policy.json").write_text(json.dumps(dict(policy, clientSha256="0"*64)))
    issue("demo", "bad-cert")
    (server/"policy.json").write_text(json.dumps(dict(policy, allow={"demo": {"OTHER_PASSWORD": "secret"}})))
    issue("demo", "wrong-key")
    (server/"policy.json").write_text(json.dumps(dict(policy, allow={"other": {password: "secret"}})))
    issue("demo", "wrong-service")
    (server/"policy.json").write_text(json.dumps(policy))
    sql("UPDATE organization_members SET role='member'")
    issue("demo", "no-owner")
    sql("UPDATE organization_members SET role='owner'")
    sql("UPDATE users SET role='general'")
    issue("demo", "no-owner")
    sql("UPDATE users SET role='admin'")
    issue("demo", "policy-change")
    (server/"policy.json").write_text(json.dumps(policy))
    for mode in ["no-uv", "origin", "rp", "epoch", "revoked"]:
        issue("demo", mode)
    sql("UPDATE passkeys SET revoked_at=NULL")
    print("PASS real PostgreSQL, mTLS enforcement, UV/origin/RP, direct admin, stale epoch and passkey revocation", flush=True)
    first = issue("cernere")
    issue("cernere", "replay")
    second = issue("demo")
    assert first != second
    assert sql("SELECT count(*) FROM security_events WHERE kind='settings.private.issued'") == b"2"
    events = sql("SELECT detail FROM security_events WHERE kind LIKE 'settings.private.%'")
    assert all(x not in events for x in proofs+[x.encode() for x in values.values()]+[cred.encode(), b"valueSha256"])
    print("PASS native issuer, channel-bound assertion replay denied, two owner TTY proofs, sanitized audit", flush=True)
    if args.local:
        assert digest(record.read_bytes()) == baseline
        print("PASS existing local installation root unchanged", flush=True)
    if args.ex:
        receiver(args, root, public, pin, values, first, second, issue)


def receiver(args, root, public, pin, values, first, second, issue):
    """Optional cross-product acceptance using the independent installed Ex package and its TTY harness."""
    assert args.ex_tests
    sys.path.insert(0, str(args.ex_tests))
    from settings_package import Fixture
    from private_override import dialogue

    ex = root/"receiver"
    f = Fixture(ex, args.ex)
    f.env.update(EXCUBITOR_RESTRICTED="1", EXCUBITOR_PRIVATE_OVERRIDE_PIN=json.dumps(pin))
    issuer = f.config["serviceRuntimeConfigs"]["excubitor"]["runtimeIssuer"]
    issuer["keys"][0].update(public_key=public, kid=pin["kid"])
    revoked = issue("demo")
    payload = base64.urlsafe_b64decode(revoked.split(".")[2]+"==")
    issuer["revoked"].append(json.loads(payload[:-64])["jti"])
    fields = {"demo": "DEMO_PASSWORD", "cernere": "CERNERE_IMAGE"}
    policy = f.config["settingsPolicy"]["demo"]
    policy["allow"]["owner"]["replace-private"] = [fields["demo"]]
    policy["secrets"].append(fields["demo"])
    f.save_config()
    catalog = ex/"ars/demo/excubitor.catalog.yaml"
    catalog.write_text("services:\n"+"".join(f"""  - code: {code}
    name: Test
    runtime: native
    cwd: {ex}/ars/demo
    exec: /usr/bin/sleep
    exec_args: ["120"]
    required_env: [{name}]
    autostart: false
    restart_policy: "no"
""" for code, name in fields.items()))
    master = os.urandom(32)
    vault = ex/"vault/vault.json"
    (ex/"vault/vault.key").write_text(b64(master))

    def entry(name):
        iv = os.urandom(12)
        data = AESGCM(master).encrypt(iv, secrets.token_hex(16).encode(), name.encode())
        return dict(updated_at=7, visibility="secret", sealed=dict(iv=b64(iv), ct=b64(data[:-16]), tag=b64(data[-16:])))

    mapping = {code: [name] for code, name in fields.items()}
    doc = dict(version=1, bindings=mapping, overrides=mapping, source_peer_id="hq",
               entries={key: entry(key) for key in [*fields.values(), "PRESERVED_KEY"]})
    vault.write_text(json.dumps(doc))
    before = vault.read_bytes()
    config = (ex/"config.enc").read_bytes()

    def call(code, proof, value=None, revision=7):
        return dialogue(f, code, fields[code], revision, proof, value or values[code])

    try:
        with (ex/"run.log").open("ab") as log:
            f.sup = subprocess.Popen([args.ex/"excubitor-supervisor", "--service-name=PrivateTest"],
                                     cwd=ex, env=f.env, stdout=log, stderr=log)
        for _ in range(180):
            assert f.sup.poll() is None
            try:
                if f.request("", dict(op="describe", service="demo"))[0] == 403:
                    break
            except OSError:
                pass
            time.sleep(.1)
        for _ in range(120):
            status = subprocess.run([args.ex/"excubitorctl","excubitor","status","--json"], cwd=ex, env=f.env,
                                    capture_output=True, timeout=6)
            if status.returncode==0 and json.loads(status.stdout)["payload"].get("state")=="running":
                break
            time.sleep(.1)
        else:
            raise RuntimeError("Ex not ready")
        time.sleep(1)  # allow supervisor catalog recovery to finish
        assert f.request(first, dict(op="describe", service="cernere"))[0] == 403
        assert not call("demo", revoked)
        assert not call("demo", first) and not call("cernere", first, "sha256:"+secrets.token_hex(32))
        assert vault.read_bytes() == before
        assert call("cernere", first) and not call("cernere", first)
        assert call("demo", second) and not call("demo", second)
        result = json.loads(vault.read_bytes())
        revision = result["entries"][fields["demo"]]["updated_at"]
        for code, name in fields.items():
            item = result["entries"].pop(name)
            doc["entries"].pop(name)
            iv, ct, tag = (base64.b64decode(item["sealed"][k]) for k in ["iv", "ct", "tag"])
            assert AESGCM(master).decrypt(iv, ct+tag, name.encode()) == values[code].encode()
        assert result == doc and (ex/"config.enc").read_bytes() == config
        assert (ex/"vault/vault.key").read_text() == b64(master)
        print("PASS native Cr grants accepted by installed Ex TTY, two replacements, wrong target/value and replay refused", flush=True)
        prior = values["demo"]
        values["demo"] = secrets.token_hex(29)
        after = vault.read_bytes()
        timed = issue("demo", revision=revision)
        time.sleep(46)
        assert not call("demo", timed, revision=revision) and vault.read_bytes() == after
        print("PASS local revocation and actual expiry at fresh revision, wrong scope, encrypted settings preserved", flush=True)
    finally:
        f.close()
    for path in ex.rglob("*"):
        if path.is_file():
            data = path.read_bytes()
            assert b"v4.public." not in data and all(v.encode() not in data for v in [*values.values(), prior])


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser()
    parser.add_argument("--local", action="store_true")
    for name in ["bin", "fixture", "pg", "pg-lib", "ex", "ex-tests"]:
        parser.add_argument("--"+name, required=name in ["bin", "fixture", "pg"], type=lambda s: Path(s).resolve())
    with tempfile.TemporaryDirectory(prefix="cr-owner-") as tmp, ExitStack() as stack:
        approval(parser.parse_args(), Path(tmp), stack)
