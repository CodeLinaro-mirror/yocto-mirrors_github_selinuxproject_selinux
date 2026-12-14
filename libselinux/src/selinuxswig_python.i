/* Author: James Athey
 */

/* Never build rpm_execcon interface */
#ifndef DISABLE_RPM
#define DISABLE_RPM
#endif

%module selinux
%{
	#include "selinux/selinux.h"
%}

%pythoncode %{

import shutil
import os

DISABLED = -1
PERMISSIVE = 0
ENFORCING = 1

def restorecon(path, recursive=False, verbose=False, force=False, nthreads=1):
    """ Restore SELinux context on a given path

    Arguments:
    path -- The pathname for the file or directory to be relabeled.

    Keyword arguments:
    recursive -- Change files and directories file labels recursively (default False)
    verbose -- Show changes in file labels (default False)
    force -- Force reset of context to match file_context for customizable files,
    and the default file context, changing the user, role, range portion  as well
    as the type (default False)
    nthreads -- The number of threads to use during relabeling, or 0 to use as many
    threads as there are online CPU cores (default 1)
    """

    restorecon_flags = SELINUX_RESTORECON_IGNORE_DIGEST | SELINUX_RESTORECON_REALPATH
    if recursive:
        restorecon_flags |= SELINUX_RESTORECON_RECURSE
    if verbose:
        restorecon_flags |= SELINUX_RESTORECON_VERBOSE
    if force:
        restorecon_flags |= SELINUX_RESTORECON_SET_SPECFILE_CTX
    selinux_restorecon_parallel(os.path.expanduser(path), restorecon_flags, nthreads)

def chcon(path, context, recursive=False):
    """ Set the SELinux context on a given path

    Keyword arguments:
    recursive -- Also set the context on everything below path, without
    following symbolic links, except for path itself (default False). The
    directory is opened before anything is labeled, and each entry is named
    relative to the open descriptor of its directory in /proc/self/fd, so that
    a directory replaced by a symbolic link in the meantime does not lead
    outside of path. Without /proc, pathnames are used for the entries as in
    selinux_restorecon(3).
    """
    is_link = os.path.islink(path)
    if not recursive or not os.path.isdir(path):
        lsetfilecon(path, context)
        return

    # A symbolic link given as path is followed, but only here.
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC
    top = os.open(path, flags if is_link else flags | os.O_NOFOLLOW)
    try:
        realpath = os.path.realpath(path)
        if is_link:
            lsetfilecon(path, context)
        else:
            fsetfilecon(top, context)

        # Names must be of the type of path, str or bytes.
        is_bytes = isinstance(path, bytes)
        have_proc = os.path.isdir("/proc/self/fd")
        for root, dirs, files, dirfd in os.fwalk(b"." if is_bytes else ".",
                                                 dir_fd=top):
            if have_proc:
                root = "/proc/self/fd/%d" % dirfd
                if is_bytes:
                    root = os.fsencode(root)
            else:
                root = os.path.normpath(os.path.join(realpath, root))
            for name in files + dirs:
                lsetfilecon(os.path.join(root, name), context)
    finally:
        os.close(top)

def copytree(src, dest):
    """ An SELinux-friendly shutil.copytree method """
    shutil.copytree(src, dest)
    restorecon(dest, recursive=True)

def install(src, dest):
    """ An SELinux-friendly shutil.move method """
    shutil.move(src, dest)
    restorecon(dest, recursive=True)

def policy_open(path, mode="r", **kwargs):
    """ Open a policy configuration file for reading, searching fallback configuration roots (see selinux_policy_open(3)). Returns a file object """
    def opener(name, flags):
        return selinux_policy_open(name, os.O_RDONLY | os.O_CLOEXEC)

    return open(os.fspath(path), mode, opener=opener, **kwargs)
%}

/* security_get_boolean_names() typemap */
%typemap(argout) (char ***names, int *len) {
	PyObject* list = PyList_New(*$2);
	int i;
	for (i = 0; i < *$2; i++) {
		PyList_SetItem(list, i, PyUnicode_FromString((*$1)[i]));
	}
	$result = SWIG_AppendOutput($result, list);
}

/* return a sid along with the result */
%typemap(argout) (security_id_t * sid) {
	if (*$1) {
                %append_output(SWIG_NewPointerObj(*$1, $descriptor(security_id_t), 0));
	} else {
		Py_INCREF(Py_None);
		%append_output(Py_None);
	}
}

%typemap(in,numinputs=0) security_id_t *(security_id_t temp) {
  $1 = &temp;
}

/*
 * Auto-supply NULL for the opaque auditdata parameter on avc_has_perm(),
 * avc_audit(), and selinux_check_access(); it is not usable from Python.
 * Restricted by parameter name so that it does not swallow other void * args.
 */
%typemap(in, numinputs=0) void *auditdata {
	$1 = NULL;
}

/*
 * security_load_policy(const void *data, size_t len) accept any
 * object exposing the buffer protocol (bytes, bytearray, mmap, ...)
 * as a single Python argument.
 */
%typemap(in) (const void *data, size_t len)(Py_buffer view) {
	view.obj = NULL;
	if (PyObject_GetBuffer($input, &view, PyBUF_SIMPLE) < 0)
		SWIG_fail;
	$1 = view.buf;
	$2 = (size_t)view.len;
}
%typemap(freearg) (const void *data, size_t len) {
	PyBuffer_Release(&view$argnum);
 }

/* Makes security_compute_user() return a Python list of contexts */
%typemap(argout) (char ***con) {
	PyObject* plist;
	int i, len = 0;
	
	if (*$1) {
		while((*$1)[len])
			len++;
		plist = PyList_New(len);
		for (i = 0; i < len; i++) {
			PyList_SetItem(plist, i, PyUnicode_FromString((*$1)[i]));
		}
	} else {
		plist = PyList_New(0);
	}

	$result = SWIG_AppendOutput($result, plist);
}

/* Makes functions in get_context_list.h return a Python list of contexts */
%typemap(argout) (char ***list) {
	PyObject* plist;
	int i;
	
	if (*$1) {
		plist = PyList_New(result);
		for (i = 0; i < result; i++) {
			PyList_SetItem(plist, i, PyUnicode_FromString((*$1)[i]));
		}
	} else {
		plist = PyList_New(0);
	}
	/* Only return the Python list, don't need to return the length anymore */
	$result = plist;
}

%typemap(in,noblock=1,numinputs=0) char ** (char * temp = 0) {
	$1 = &temp;
}
%typemap(freearg,match="in") char ** "";
%typemap(argout,noblock=1) char ** {
	if (*$1) {
		%append_output(SWIG_FromCharPtr(*$1));
		freecon(*$1);
	}
	else {
		Py_INCREF(Py_None);
		%append_output(Py_None);
	}
}

%typemap(in,noblock=1,numinputs=0) char ** (char * temp = 0) {
	$1 = &temp;
}
%typemap(freearg,match="in") char ** "";
%typemap(argout,noblock=1) char ** {
	if (*$1) {
		%append_output(SWIG_FromCharPtr(*$1));
		free(*$1);
	}
	else {
		Py_INCREF(Py_None);
		%append_output(Py_None);
	}
}

%include "selinuxswig_python_exception.i"
%include "selinuxswig.i"
