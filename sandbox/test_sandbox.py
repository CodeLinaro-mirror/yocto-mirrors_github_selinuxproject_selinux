import unittest
import os
import shutil
import sys
from tempfile import mkdtemp, TemporaryFile
from subprocess import Popen, PIPE


class SandboxTests(unittest.TestCase):

    def assertDenied(self, err):
        self.assertTrue(b'Permission denied' in err,
                        '"Permission denied" not found in %r' % err)

    def assertNotFound(self, err):
        self.assertTrue(b'not found' in err,
                        '"not found" not found in %r' % err)

    def assertFailure(self, status):
        self.assertTrue(status != 0,
                        '"Succeeded when it should have failed')

    def assertSuccess(self, status, err):
        self.assertTrue(status == 0,
                        '"Sandbox should have succeeded for this test %r' % err)

    def test_simple_success(self):
        "Verify that we can read file descriptors handed to sandbox"
        p1 = Popen(['cat', '/etc/passwd'], stdout=PIPE)
        p2 = Popen([sys.executable, 'sandbox', 'grep', 'root'], stdin=p1.stdout, stdout=PIPE)
        p1.stdout.close()
        out, err = p2.communicate()
        self.assertTrue(b'root' in out)

    def test_no_leftover(self):
        "Verify that no descendant of the command outlives sandbox"
        # The leftover sleeps for an unusual number of seconds to be found
        # by, and output goes to a file it cannot keep this test waiting on.
        tag = str(60 + os.getpid() % 1000 / 1000.0)
        cmd = "trap '' TERM HUP; setsid /bin/sleep %s & /bin/sleep 1" % tag
        with TemporaryFile() as out:
            p = Popen([sys.executable, 'sandbox', '/bin/sh', '-c', cmd],
                      stdout=out, stderr=out)
            p.wait()
            out.seek(0)
            self.assertSuccess(p.returncode, out.read())
        left = Popen(['pgrep', '-f', '^/bin/sleep %s$' % tag], stdout=PIPE)
        pids = left.communicate()[0].split()
        for pid in pids:
            os.kill(int(pid), 9)
        self.assertEqual(pids, [], 'a descendant outlived sandbox')

    def load_sandbox(self):
        import importlib.util
        from importlib.machinery import SourceFileLoader
        loader = SourceFileLoader('sandbox_script', 'sandbox')
        spec = importlib.util.spec_from_loader(loader.name, loader)
        module = importlib.util.module_from_spec(spec)
        loader.exec_module(module)
        return module

    def test_list_children_without_proc_children(self):
        "Verify that children are found without /proc/PID/task/TID/children"
        import builtins
        import time
        from unittest import mock
        sandbox = self.load_sandbox()
        real_open = builtins.open

        def no_children_file(path, *args, **kwargs):
            if str(path).endswith("/children"):
                raise FileNotFoundError(2, 'No such file or directory', path)
            return real_open(path, *args, **kwargs)
        pid = os.fork()
        if pid == 0:
            time.sleep(30)
            os._exit(0)
        try:
            self.assertIn(pid, sandbox.list_children())
            with mock.patch.object(builtins, 'open', no_children_file):
                self.assertIn(pid, sandbox.list_children())
        finally:
            os.kill(pid, 9)
            os.waitpid(pid, 0)

    def test_leftover_kill_denied(self):
        "Verify that sandbox waits for a leftover that it may not kill"
        import signal
        import time
        from unittest import mock
        sandbox = self.load_sandbox()
        denied = PermissionError(1, 'Operation not permitted')
        pid = os.fork()
        if pid == 0:
            time.sleep(2)
            os._exit(0)
        start = time.monotonic()
        with mock.patch.object(sandbox.os, 'kill', side_effect=denied), \
                mock.patch.object(sandbox.sys, 'stderr') as err:
            sandbox.reap_descendants()
        self.assertGreaterEqual(time.monotonic() - start, 1.5)
        self.assertIn('waiting for it to exit', err.write.call_args_list[0][0][0])
        self.assertRaises(ChildProcessError, os.waitpid, pid, os.WNOHANG)

        # an interrupt while waiting gives up, naming the leftover
        pid = os.fork()
        if pid == 0:
            time.sleep(30)
            os._exit(0)

        def interrupt(signum, frame):
            raise KeyboardInterrupt
        old = signal.signal(signal.SIGALRM, interrupt)
        signal.alarm(1)
        try:
            with mock.patch.object(sandbox.os, 'kill', side_effect=denied), \
                    mock.patch.object(sandbox.sys, 'stderr') as err:
                self.assertRaises(KeyboardInterrupt, sandbox.reap_descendants)
            self.assertIn(str(pid), err.write.call_args_list[-1][0][0])
        finally:
            signal.alarm(0)
            signal.signal(signal.SIGALRM, old)
            os.kill(pid, signal.SIGKILL)
            os.waitpid(pid, 0)

    def test_cant_kill(self):
        "Verify that we cannot send kill signal in the sandbox"
        pid = os.getpid()
        p = Popen([sys.executable, 'sandbox', 'kill', '-HUP', str(pid)], stdout=PIPE, stderr=PIPE)
        out, err = p.communicate()
        self.assertDenied(err)

    def test_cant_ping(self):
        "Verify that we can't ping within the sandbox"
        p = Popen([sys.executable, 'sandbox', 'ping', '-c 1 ', '127.0.0.1'], stdout=PIPE, stderr=PIPE)
        out, err = p.communicate()
        self.assertDenied(err)

    def test_cant_mkdir(self):
        "Verify that we can't mkdir within the sandbox"
        p = Popen([sys.executable, 'sandbox', 'mkdir', '~/test'], stdout=PIPE, stderr=PIPE)
        out, err = p.communicate()
        self.assertFailure(p.returncode)

    def test_cant_list_homedir(self):
        "Verify that we can't list homedir within the sandbox"
        p = Popen([sys.executable, 'sandbox', 'ls', '~'], stdout=PIPE, stderr=PIPE)
        out, err = p.communicate()
        self.assertFailure(p.returncode)

    def test_cant_send_mail(self):
        "Verify that we can't send mail within the sandbox"
        p = Popen([sys.executable, 'sandbox', 'mail'], stdout=PIPE, stderr=PIPE)
        out, err = p.communicate()
        self.assertDenied(err)

    def test_cant_sudo(self):
        "Verify that we can't run sudo within the sandbox"
        p = Popen([sys.executable, 'sandbox', 'sudo'], stdout=PIPE, stderr=PIPE)
        out, err = p.communicate()
        self.assertFailure(p.returncode)

    def test_mount(self):
        "Verify that we mount a file system"
        p = Popen([sys.executable, 'sandbox', '-M', 'id'], stdout=PIPE, stderr=PIPE)
        out, err = p.communicate()
        self.assertSuccess(p.returncode, err)

    def test_set_level(self):
        "Verify that we set level a file system"
        p = Popen([sys.executable, 'sandbox', '-l', 's0', 'id'], stdout=PIPE, stderr=PIPE)
        out, err = p.communicate()
        self.assertSuccess(p.returncode, err)

    def test_homedir(self):
        "Verify that we set homedir a file system"
        homedir = mkdtemp(dir=".", prefix=".sandbox_test")
        p = Popen([sys.executable, 'sandbox', '-H', homedir, '-M', 'id'], stdout=PIPE, stderr=PIPE)
        out, err = p.communicate()
        shutil.rmtree(homedir)
        self.assertSuccess(p.returncode, err)

    def test_tmpdir(self):
        "Verify that we set tmpdir a file system"
        tmpdir = mkdtemp(dir="/tmp", prefix=".sandbox_test")
        p = Popen([sys.executable, 'sandbox', '-T', tmpdir, '-M', 'id'], stdout=PIPE, stderr=PIPE)
        out, err = p.communicate()
        shutil.rmtree(tmpdir)
        self.assertSuccess(p.returncode, err)

    def test_include_file(self):
        "Verify that sandbox can copy a file in the sandbox home and use it"
        p = Popen([sys.executable, 'sandbox', '-i' ,'test_sandbox.py' , '-M', '/bin/cat', 'test_sandbox.py'],
                  stdout=PIPE, stderr=PIPE)
        out, err = p.communicate()
        self.assertSuccess(p.returncode, err)


if __name__ == "__main__":
    import selinux
    if selinux.is_selinux_enabled() and selinux.security_getenforce() == 1:
        unittest.main()
    else:
        print("SELinux must be in enforcing mode for this test")
