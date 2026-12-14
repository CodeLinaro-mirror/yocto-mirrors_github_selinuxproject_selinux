import ast
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock


if os.environ.get("SELINUX_TEST_BINDING"):
    import selinux
    chcon = selinux.chcon
else:
    # Exercise the exact helper without requiring a built Python extension.
    source = (Path(__file__).resolve().parents[1] / "src" /
              "selinuxswig_python.i").read_text()
    code = source.split("%pythoncode %{", 1)[1].split("%}", 1)[0]
    function = next(node for node in ast.parse(code).body
                    if isinstance(node, ast.FunctionDef) and
                    node.name == "chcon")
    namespace = {"os": os}
    exec(compile(ast.Module(body=[function], type_ignores=[]),
                 "selinuxswig_python.i", "exec"), namespace)
    chcon = namespace["chcon"]

CONTEXT = "system_u:object_r:test_t:s0"


class ChconRecursiveTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.base = os.path.realpath(directory.name)
        self.tree = os.path.join(self.base, "tree")
        self.outside = os.path.join(self.base, "outside")
        for name in ["tree/a/sub", "tree/b", "outside/dir"]:
            os.makedirs(os.path.join(self.base, name))
        for name in ["tree/file", "tree/a/file", "tree/a/sub/file",
                     "tree/b/file", "outside/file", "outside/dir/file"]:
            Path(self.base, name).touch()

        # Stand in for lsetfilecon(): record the file each call would label.
        # Like lsetfilecon(), resolve every component except the last one.
        self.labelled = []
        self.requested = []
        self.on_label = None
        patcher = mock.patch.dict(chcon.__globals__,
                                  {"lsetfilecon": self.lsetfilecon,
                                   "fsetfilecon": self.fsetfilecon})
        patcher.start()
        self.addCleanup(patcher.stop)

    def lsetfilecon(self, path, context):
        self.assertEqual(context, CONTEXT)
        parent, name = os.path.split(path)
        target = os.path.join(os.path.realpath(parent), name)
        os.lstat(target)
        self.requested.append(path)
        self.record(target)

    def fsetfilecon(self, fd, context):
        self.assertEqual(context, CONTEXT)
        target = os.readlink("/proc/self/fd/%d" % fd)
        self.requested.append(target)
        self.record(target)

    def record(self, target):
        self.labelled.append(target)
        if self.on_label:
            self.on_label(target)

    def assert_inside(self, *trees):
        escaped = [path for path in self.labelled
                   if not any((path + os.sep).startswith(tree + os.sep)
                              for tree in trees)]
        self.assertEqual(escaped, [])

    def paths(self, *names):
        return sorted(os.path.join(self.base, name) for name in names)

    def test_not_recursive(self):
        chcon(self.tree, CONTEXT)
        self.assertEqual(self.labelled, [self.tree])

    def test_recursive(self):
        os.symlink(self.outside, os.path.join(self.tree, "dirlink"))
        os.symlink("missing", os.path.join(self.tree, "a", "dangling"))
        chcon(self.tree, CONTEXT, recursive=True)
        self.assertEqual(self.labelled[0], self.tree)
        self.assertEqual(sorted(self.labelled),
                         self.paths("tree", "tree/a", "tree/a/dangling",
                                    "tree/a/file", "tree/a/sub",
                                    "tree/a/sub/file", "tree/b",
                                    "tree/b/file", "tree/dirlink",
                                    "tree/file"))

    def test_recursive_without_proc(self):
        isdir = os.path.isdir

        def isdir_without_proc(path):
            return not path.startswith("/proc/") and isdir(path)

        with mock.patch("os.path.isdir", isdir_without_proc):
            chcon(self.tree, CONTEXT, recursive=True)
        self.assertEqual(sorted(self.requested),
                         self.paths("tree", "tree/a", "tree/a/file",
                                    "tree/a/sub", "tree/a/sub/file",
                                    "tree/b", "tree/b/file", "tree/file"))

    def test_recursive_symlink_argument(self):
        link = os.path.join(self.base, "link")
        os.symlink("tree", link)
        chcon(link, CONTEXT, recursive=True)
        self.assertEqual(self.labelled[0], link)
        self.assertEqual(sorted(self.labelled),
                         self.paths("link", "tree/a", "tree/a/file",
                                    "tree/a/sub", "tree/a/sub/file",
                                    "tree/b", "tree/b/file", "tree/file"))

    def test_recursive_not_a_directory(self):
        for name in ["file", "dangling"]:
            with self.subTest(name=name):
                path = os.path.join(self.tree, name)
                if name == "dangling":
                    os.symlink("missing", path)
                self.labelled.clear()
                chcon(path, CONTEXT, recursive=True)
                self.assertEqual(self.labelled, [path])

    def test_recursive_directory_replaced_by_symlink(self):
        subdirs = self.paths("tree/a", "tree/b")
        replaced = []

        def replace_unvisited_directory(target):
            # The walk has entered the first subdirectory and has already
            # seen that the other one is a directory: swap that one now.
            parent = os.path.dirname(target)
            if replaced or parent not in subdirs:
                return
            victim = subdirs[1 - subdirs.index(parent)]
            os.rename(victim, os.path.join(self.base, "moved"))
            os.symlink(self.outside, victim)
            replaced.append(victim)

        self.on_label = replace_unvisited_directory
        chcon(self.tree, CONTEXT, recursive=True)
        self.assertEqual(len(replaced), 1)
        self.assert_inside(self.tree)

    def replace_once(self, victim, moved):
        """ Replace victim by a link to outside after the first label """
        def replace(target):
            self.on_label = None
            os.rename(victim, moved)
            os.symlink(self.outside, victim)
        self.on_label = replace

    def test_recursive_root_replaced_by_symlink(self):
        moved = os.path.join(self.base, "moved")
        self.replace_once(self.tree, moved)
        chcon(self.tree, CONTEXT, recursive=True)
        self.assertEqual(self.labelled[0], self.tree)
        self.assert_inside(self.tree, moved)
        self.assertIn(os.path.join(moved, "a/sub/file"), self.labelled)

    def test_recursive_root_replaced_before_open(self):
        real_open = os.open

        def replace_and_open(path, *args, **kwargs):
            if path == self.tree:
                os.rename(self.tree, os.path.join(self.base, "moved"))
                os.symlink(self.outside, self.tree)
            return real_open(path, *args, **kwargs)

        with mock.patch("os.open", replace_and_open):
            with self.assertRaises(OSError):
                chcon(self.tree, CONTEXT, recursive=True)
        self.assertEqual(self.labelled, [])

    def test_recursive_symlink_target_replaced(self):
        link = os.path.join(self.base, "link")
        os.symlink("tree", link)
        moved = os.path.join(self.base, "moved")
        self.replace_once(self.tree, moved)
        chcon(link, CONTEXT, recursive=True)
        self.assertEqual(self.labelled[0], link)
        self.assert_inside(link, moved)
        self.assertIn(os.path.join(moved, "a/sub/file"), self.labelled)

    def test_recursive_symlink_replaced(self):
        link = os.path.join(self.base, "link")
        os.symlink("tree", link)
        self.replace_once(link, os.path.join(self.base, "moved"))
        chcon(link, CONTEXT, recursive=True)
        self.assert_inside(link, self.tree)
        self.assertIn(os.path.join(self.tree, "a/sub/file"), self.labelled)

    def test_recursive_bytes(self):
        isdir = os.path.isdir
        for proc in [True, False]:
            with self.subTest(proc=proc):
                self.labelled.clear()
                with mock.patch("os.path.isdir", lambda path:
                                (proc or path != "/proc/self/fd") and
                                isdir(path)):
                    chcon(os.fsencode(self.tree), CONTEXT, recursive=True)
                self.assertEqual(sorted(map(os.fsdecode, self.labelled)),
                                 self.paths("tree", "tree/a", "tree/a/file",
                                            "tree/a/sub", "tree/a/sub/file",
                                            "tree/b", "tree/b/file",
                                            "tree/file"))

    def test_recursive_descriptors(self):
        before = len(os.listdir("/proc/self/fd"))
        chcon(self.tree, CONTEXT, recursive=True)
        self.assertEqual(len(os.listdir("/proc/self/fd")), before)


if __name__ == "__main__":
    unittest.main()
