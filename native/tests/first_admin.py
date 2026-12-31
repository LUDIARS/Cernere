"""First-admin acceptance on a disposable PostgreSQL cluster, Redis and actual native commands."""
import argparse
import base64
import hashlib
import http.client
import json
import os
from pathlib import Path
import secrets
import socket
import subprocess
import tempfile
import time
import uuid
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack

from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec


def b64(data):
    return base64.urlsafe_b64encode(data).decode().rstrip("=")


def port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def stop(proc):
    if proc.poll() is None:
        proc.terminate()
        proc.wait(timeout=20)


def check_browser(chromium, origin, web_port, approve, empty, sql):
    # Optional local verification with a virtual UV authenticator. Only the
    # synthetic HTTPS origin is routed to the isolated public web listener.
    from playwright.sync_api import sync_playwright

    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(executable_path=str(chromium), headless=True)
        context = browser.new_context(viewport={"width": 375, "height": 860})
        page = context.new_page()
        cdp = context.new_cdp_session(page)
        cdp.send("WebAuthn.enable")
        cdp.send("WebAuthn.addVirtualAuthenticator", {"options": {
            "protocol": "ctap2", "transport": "internal", "hasResidentKey": True,
            "hasUserVerification": True, "isUserVerified": True, "automaticPresenceSimulation": True}})

        def route_local(route):
            req = route.request
            if not req.url.startswith(origin+"/"):
                route.abort()
                return
            headers = {**req.all_headers(), "host": origin.split("://")[1], "x-forwarded-proto": "https"}
            reply = route.fetch(url="http://127.0.0.1:"+web_port+req.url[len(origin):],
                                headers=headers, max_redirects=0)
            route.fulfill(response=reply)

        context.route("**/*", route_local)
        page.goto(origin+"/login")
        page.locator("[data-start]").click()
        page.locator("input[autocomplete=nickname]").fill("Example owner")
        page.get_by_role("button", name="はじめる", exact=True).click()
        panel = page.locator("[data-registration-digest]")
        panel.wait_for(state="visible")
        assert page.evaluate("document.documentElement.scrollWidth <= window.innerWidth")
        empty()
        approve(panel.text_content())
        page.locator("[data-continue-owner]").click()
        page.wait_for_url("**/onboarding*")
        assert sql("SELECT role,access_status FROM users") == b"admin|active"
        browser.close()
        print("PASS mobile Chromium virtual UV /login to first admin via real operator CLI", flush=True)


def check(args, root, cleanup):
    pg, bins = args.pg, args.bin
    system = dict(HOME=str(root), LC_ALL="C", PATH="/usr/bin:/bin")
    if args.pg_lib:
        system["LD_LIBRARY_PATH"] = str(args.pg_lib)

    def command(cmd, env, data=None, ok=True):
        result = subprocess.run(cmd, env=env, cwd=root, input=data, capture_output=True, timeout=60)
        assert (result.returncode == 0) == ok, (Path(cmd[0]).name, result.returncode)
        return result.stdout.strip()

    def spawn(cmd, env, data=None):
        process = subprocess.Popen(cmd, cwd=root, env=env, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                   stderr=subprocess.DEVNULL)
        cleanup.callback(stop, process)
        if data:
            process.stdin.write(data)
        process.stdin.close()
        return process

    def sql(query, db="postgres"):
        return command([pg/"psql", "-qAtX", "-v", "ON_ERROR_STOP=1", "-h", root, "-U", "test", "-d", db],
                       system, query.encode())

    command([pg/"initdb", "-D", "pg", "-U", "test", "--encoding=UTF8", "--no-locale",
             "--no-sync", "--auth-local=trust", "--auth-host=reject"], system)

    def postgres():
        db = spawn([pg/"postgres", "-D", "pg", "-h", "", "-k", root, "-c", "log_statement=none",
                    "-c", "log_min_error_statement=panic"], system)
        for _ in range(150):
            if (root/".s.PGSQL.5432").is_socket():
                time.sleep(.25)
                assert sql("SELECT 1") == b"1"
                return db
            time.sleep(.1)
        raise RuntimeError("test database unavailable")

    cluster = postgres()
    redis_port, password = port(), secrets.token_hex(32)
    redis_cmd = [args.redis, "-"] if args.redis else [
        "docker", "run", "--rm", "--pull=never", "-i", "--network=host", "redis:7", "redis-server", "-"]
    redis = spawn(redis_cmd, system,
                  f'bind 127.0.0.1\nport {redis_port}\nrequirepass {password}\nsave ""\nappendonly no\n'.encode())
    rp = "id.example.test"
    origin = "https://"+rp
    (root/"keys").mkdir()
    env = dict(HOME=str(root), PATH="/usr/bin:/bin", CERNERE_ENV="test", CERNERE_KEY_MODE="local",
               CERNERE_KEY_DIR=str(root/"keys"), DATABASE_URL="postgresql://test@/postgres?host="+str(root),
               REDIS_URL=f"redis://:{password}@127.0.0.1:{redis_port}", CERNERE_MIGRATIONS_SKIP="glab",
               LISTEN_HOST="127.0.0.1", LISTEN_PORT=str(port()), CERNERE_WEB_PORT=str(port()),
               FRONTEND_URL=origin, WEBAUTHN_RP_ID=rp, WEBAUTHN_ORIGINS=origin, CERNERE_PUBLIC_URL=origin,
               CERNERE_TRUSTED_PROXIES="127.0.0.1,::1", CERNERE_DEVICE_SESSIONS_ENABLED="true")
    migrations = Path(__file__).resolve().parents[2]/"migrations"
    migrate = bins/"cernere-migrate"
    init = [migrate, "--owner-only-first-admin", migrations]
    command(init, env)
    record = root/"keys/cernere-root-v1"
    key_hash = hashlib.sha256(record.read_bytes()).digest()
    command(init, env, ok=False)
    assert sql("SELECT count(*) FROM first_admin_setup WHERE consumed_at IS NULL") == b"1"

    for _ in range(100):
        assert redis.poll() is None
        try:
            with socket.create_connection(("127.0.0.1", redis_port), timeout=1):
                break
        except OSError:
            time.sleep(.1)
    else:
        raise RuntimeError("test Redis unavailable")

    def serve():
        server = spawn([bins/"cernere-server"], env)
        for _ in range(180):
            assert redis.poll() is None and server.poll() is None
            try:
                with socket.create_connection(("127.0.0.1", int(env["CERNERE_WEB_PORT"])), timeout=1):
                    return server
            except OSError:
                time.sleep(.1)
        raise RuntimeError("test server unavailable")

    server = serve()

    calls = iter(range(1, 255))

    def send(route, payload, source=origin):
        c = http.client.HTTPConnection("127.0.0.1", int(env["LISTEN_PORT"]), timeout=10)
        try:
            c.request("POST", "/api/auth/passkey/"+route, json.dumps(payload),
                      {"Origin": source, "Host": rp, "Content-Type": "application/json",
                       "CF-Connecting-IP": "192.0.2."+str(next(calls))})
            reply = c.getresponse()
            return reply.status, json.loads(reply.read())
        finally:
            c.close()

    def signup(first=True, uv=True):
        status, start = send("signup-begin", {})
        assert status == 200 and start.get("ownerSetup", False) == first, status
        user_key = ec.generate_private_key(ec.SECP256R1())
        point = user_key.public_key().public_numbers()
        cose = bytes.fromhex("a5010203262001215820"+format(point.x, "064x")+"225820"+format(point.y, "064x"))
        credential = os.urandom(32)
        data = json.dumps(dict(type="webauthn.create", origin=origin, crossOrigin=False,
                               challenge=start["options"]["challenge"]), separators=(",", ":")).encode()
        auth = hashlib.sha256(rp.encode()).digest()+bytes([69 if uv else 65])+bytes(20)+b"\x00\x20"+credential+cose
        signature = user_key.sign(auth+hashlib.sha256(data).digest(), ec.ECDSA(hashes.SHA256()))
        blob = (b"\xa3\x63fmt\x66packed\x68authData\x58"+bytes([len(auth)])+auth+
                b"\x67attStmt\xa2\x63alg\x26\x63sig\x58"+bytes([len(signature)])+signature)
        response = dict(type="public-key", id=b64(credential), rawId=b64(credential),
                        response=dict(attestationObject=b64(blob), clientDataJSON=b64(data)))
        fingerprint = hashlib.sha256(("cernere:first-admin:v1."+start["signupId"]+"."+b64(data)+"."+b64(blob)).encode()).hexdigest()
        return dict(signupId=start["signupId"], response=response), fingerprint

    def approve(fingerprint, ok=True):
        command([bins/"cernere-admin", "approve-first-admin", fingerprint], env, ok=ok)

    def expire():
        sql("UPDATE first_admin_setup SET approved_until=clock_timestamp()-interval '1 second' WHERE approved_until IS NOT NULL")

    def empty():
        assert sql("SELECT (SELECT count(*) FROM users),(SELECT count(*) FROM passkeys),"
                   "(SELECT count(*) FROM refresh_sessions),consumed_at IS NULL FROM first_admin_setup") == b"0|0|0|t"

    if args.browser:
        return check_browser(args.browser, origin, env["CERNERE_WEB_PORT"], approve, empty, sql)

    assert send("signup-begin", {}, "https://elsewhere.example.test")[0] in (400, 403)
    assert send("signup-begin", {"ownerSetup": True})[0] == 400
    command([pg/"psql", "-qAtX", "-v", "ON_ERROR_STOP=1", "-h", root, "-U", "test", "-d", "postgres"],
            system, b"INSERT INTO users(id,login,display_name) VALUES(gen_random_uuid(),'early','Early')", ok=False)
    command([bins/"cernere-admin", "approve-first-admin", "--json"], env, ok=False)
    command([bins/"cernere-admin", "approve-first-admin", "0"*64], {}, ok=False)
    unapproved, _ = signup()
    assert send("signup-finish", unapproved)[0] == 403
    for field, value in [("venueChallengeId", str(uuid.uuid4())), ("federation", {}),
                         ("vobToken", "invalid"), ("role", "admin")]:
        request, _ = signup()
        assert 400 <= send("signup-finish", dict(request, **{field: value}))[0] < 500
    request, _ = signup()
    assert send("composite-signup-finish", dict(request, code_challenge=b64(os.urandom(32))))[0] == 403
    bad, code = signup(uv=False)
    approve(code)
    assert send("signup-finish", bad)[0] == 400
    expire()
    expired, code = signup()
    approve(code)
    expire()
    assert send("signup-finish", expired)[0] == 403
    empty()
    print("PASS no public claim, invalid UV, expired approval, venue, VOB, federation, composite and role denied", flush=True)

    # Inject a failure *after* grant consumption and user creation in the isolated test DB.
    sql("ALTER TABLE refresh_sessions ADD CONSTRAINT test_rollback CHECK (false)")
    broken, code = signup()
    approve(code)
    assert send("signup-finish", broken)[0] >= 400
    empty()
    assert send("signup-finish", broken)[0] == 400
    sql("ALTER TABLE refresh_sessions DROP CONSTRAINT test_rollback")
    expire()
    print("PASS transaction rollback preserves setup and one-use challenge cannot be replayed", flush=True)

    one, first_code = signup()
    two, second_code = signup()
    with ThreadPoolExecutor(2) as pool:
        def race(code):
            return subprocess.run([bins/"cernere-admin", "approve-first-admin", code],
                                  cwd=root, env=env, capture_output=True, timeout=30).returncode
        codes = list(pool.map(race, [first_code, second_code]))
        assert sorted(codes) == [0, 1]
    if codes[0] != 0:
        one, two = two, one
    approve(second_code, ok=False)
    with ThreadPoolExecutor(3) as pool:
        attempts = list(pool.map(lambda form: send("signup-finish", form), [one, two, one]))
    assert sorted(s for s, _ in attempts) == [201, 400, 403], [s for s, _ in attempts]
    result = next(data for status, data in attempts if status == 201)
    assert result["user"]["role"] == "admin"
    assert json.loads(base64.urlsafe_b64decode(result["accessToken"].split(".")[1]+"=="))["role"] == "admin"
    assert sql("SELECT role,access_status,registration_origin FROM users") == b"admin|active|outside_venue"
    assert sql("SELECT count(*) FROM security_events WHERE kind='admin.first_registration'") == b"1"
    assert sql("SELECT count(*) FROM first_admin_setup WHERE consumed_at IS NOT NULL AND approval_sha256 IS NULL") == b"1"
    print("PASS concurrent requests yield one direct active admin, consistent JWT and durable audit", flush=True)

    stop(server)
    stop(cluster)
    postgres()
    command([migrate, migrations], env)
    serve()
    approve(first_code, ok=False)
    follow, _ = signup(first=False)
    status, answer = send("signup-finish", follow)
    assert status == 201 and answer["user"]["role"] == "general"
    assert sql("SELECT count(*) FROM users WHERE role='general' AND access_status='pending'") == b"1"
    sql("DELETE FROM users")
    command(init, env, ok=False)
    approve(first_code, ok=False)
    follow, _ = signup(first=False)
    assert send("signup-finish", follow)[0] == 201
    assert sql("SELECT role,access_status FROM users") == b"general|pending"
    assert hashlib.sha256(record.read_bytes()).digest() == key_hash
    print("PASS DB restart, normal signup, all users deleted, no re-arm, same installation key", flush=True)

    sql("CREATE DATABASE upgrade")
    (root/"old").mkdir()
    old = dict(env, DATABASE_URL="postgresql://test@/upgrade?host="+str(root), CERNERE_KEY_DIR=str(root/"old"))
    previous = root/"previous"
    previous.mkdir()
    for f in migrations.iterdir():
        if f.is_file() and (f.suffix != ".sql" or f.name < "090_"):
            (previous/f.name).symlink_to(f)
    command([migrate, previous], old)
    command(init, old, ok=False)
    sql("INSERT INTO users(id,login,display_name,role,access_status) "
        "SELECT gen_random_uuid(),'old-'||n,'Example','general','pending' FROM generate_series(1,12) n;"
        "INSERT INTO passkeys(id,user_id,credential_id,public_key) SELECT gen_random_uuid(),id,id::text,"
        "uuid_send(id) FROM users", "upgrade")

    def existing():
        return (hashlib.sha256((root/"old/cernere-root-v1").read_bytes()).digest(),
                hashlib.sha256(sql("SELECT json_agg(u ORDER BY id)::text FROM users u;"
                                   "SELECT json_agg(p ORDER BY id)::text FROM passkeys p", "upgrade")).digest())

    baseline = existing()
    command([migrate, migrations], old)
    command(init, old, ok=False)
    command([bins/"cernere-admin", "approve-first-admin", first_code], old, ok=False)
    assert sql("SELECT count(*) FROM first_admin_setup", "upgrade") == b"0" and baseline == existing()
    print("PASS prior empty schema refused, upgrade keeps 12 synthetic users, roles, passkeys and root", flush=True)


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser()
    for option in ["bin", "pg", "pg-lib", "redis", "browser"]:
        parser.add_argument("--"+option, required=option in ("bin", "pg"), type=lambda x: Path(x).absolute())
    with tempfile.TemporaryDirectory(prefix="cr-first-") as tmp, ExitStack() as stack:
        check(parser.parse_args(), Path(tmp), stack)
