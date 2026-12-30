#!/usr/bin/env python3
"""orphan.py LOPAN-CODE: a program starts `lopan-code serve`, has it open a folder, and is killed while that is being read (its `git`, a
stand-in, gives no answer). Prints how many seconds lopan-code outlived it, or `stays`; `early`, if it was not reading."""
import os, signal, subprocess, sys, tempfile, time

code = os.path.abspath(sys.argv[1])
if sys.argv[2:]:  # the program that is killed
    p = subprocess.Popen([code, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    body = sys.argv[2].encode() + b"\t"
    p.stdin.write(b"open\t%d\n%s" % (len(body), body))
    p.stdin.flush()
    print(p.pid, flush=True)
    print("answered" if p.stdout.readline() else "ended", flush=True)
    time.sleep(60)


def runs(pid):
    try:  # (dead, and its new parent has not looked yet: that is ended, too)
        return subprocess.run(["ps", "-o", "stat=", "-p", str(pid)], capture_output=True, text=True).stdout.strip()[:1] not in ("", "Z")
    except OSError:
        return False


with tempfile.TemporaryDirectory() as top:
    os.makedirs(top + "/bin")
    os.makedirs(top + "/p/.git")
    with open(top + "/p/a.c", "w") as f:
        f.write("int a;\n")
    with open(top + "/bin/git", "w") as f:
        f.write(f"#!/bin/sh\necho $$ >> '{top}/asked'\nexec sleep 30\n")
    os.chmod(top + "/bin/git", 0o755)
    env = dict(os.environ, PATH=top + "/bin:" + os.environ["PATH"])
    asker = subprocess.Popen([sys.executable, "-I", __file__, code, top + "/p"], stdout=subprocess.PIPE, env=env)
    pid = int(asker.stdout.readline())
    until = time.time() + 20
    while not os.path.exists(top + "/asked") and time.time() < until:
        time.sleep(0.05)
    if not os.path.exists(top + "/asked") or not runs(pid):
        print("early")
    else:
        asker.send_signal(signal.SIGKILL)
        asker.wait()
        since = time.time()
        while runs(pid) and time.time() < since + 10:
            time.sleep(0.1)
        print("stays" if runs(pid) else int(time.time() - since))
        if runs(pid):
            os.kill(pid, signal.SIGKILL)
    if asker.poll() is None:
        asker.kill()
    for git in open(top + "/asked").read().split() if os.path.exists(top + "/asked") else []:
        try:
            os.kill(int(git), signal.SIGKILL)
        except OSError:
            pass
