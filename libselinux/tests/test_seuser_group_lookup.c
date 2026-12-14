#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <selinux/selinux.h>

/*
 * getseuserbyname() must not treat a failed user or group lookup as "not
 * a member": only an entry for the user itself may still decide the mapping.
 * The passwd and group databases are replaced by the fakes below, so the
 * test depends on no host account and changes no host configuration.
 */

int __wrap_is_selinux_mls_enabled(void);
int __wrap_getpwnam_r(const char *name, struct passwd *pwd, char *buf,
		      size_t buflen, struct passwd **result);
int __wrap_getgrnam_r(const char *name, struct group *grp, char *buf,
		      size_t buflen, struct group **result);
int __wrap_getgrouplist(const char *user, gid_t group, gid_t *groups,
			int *ngroups);
void *__wrap_malloc(size_t size);
void *__real_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__real_calloc(size_t nmemb, size_t size);

#define GID_STAFF 100
#define GID_CONFINED 200
#define GID_OTHER 300

enum fault {
	FAULT_NONE,
	FAULT_PWNAM, /* getpwnam_r() fails with EIO */
	FAULT_PWNAM_RETRY, /* ... asks once for a larger buffer */
	FAULT_PWNAM_RETRY_OOM, /* ... and that buffer cannot be allocated */
	FAULT_GRNAM, /* getgrnam_r(fault_group) fails with EMFILE */
	FAULT_GRNAM_RETRY, /* ... asks once for a larger buffer */
	FAULT_GRNAM_RETRY_OOM, /* ... and that buffer cannot be allocated */
	FAULT_LIST_NO_COUNT, /* getgrouplist() fails without a count */
	FAULT_LIST_OOM, /* the group list cannot be allocated */
	FAULT_LIST_GROWN, /* the group list grew between the two calls */
	FAULT_LIST_PARTIAL, /* the group list lacks a group, without an error */
};

static enum fault fault;
static const char *fault_group;
static unsigned int grnam_calls, fault_hits, cases;
static int fail_malloc, fail_calloc;
static unsigned int logged;

static int __attribute__((format(printf, 2, 3)))
log_callback(int type, const char *fmt, ...)
{
	char msg[256];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	if (type == SELINUX_ERROR && strstr(msg, "dave") &&
	    strstr(msg, "group confined"))
		logged++;
	return 0;
}

int __wrap_is_selinux_mls_enabled(void)
{
	return 1;
}

int __wrap_getpwnam_r(const char *name, struct passwd *pwd, char *buf,
		      size_t buflen, struct passwd **result)
{
	static size_t first_buflen;

	(void)buf;
	*result = NULL;
	if (fault == FAULT_PWNAM) {
		fault_hits++;
		return EIO;
	}
	if (fault == FAULT_PWNAM_RETRY || fault == FAULT_PWNAM_RETRY_OOM) {
		if (!fault_hits++) {
			first_buflen = buflen;
			fail_malloc = fault == FAULT_PWNAM_RETRY_OOM;
			return ERANGE;
		}
		assert(buflen == 2 * first_buflen);
	}
	if (strcmp(name, "alice") && strcmp(name, "bob"))
		return 0;
	memset(pwd, 0, sizeof(*pwd));
	pwd->pw_gid = strcmp(name, "alice") ? GID_OTHER : GID_STAFF;
	*result = pwd;
	return 0;
}

int __wrap_getgrnam_r(const char *name, struct group *grp, char *buf,
		      size_t buflen, struct group **result)
{
	static size_t first_buflen;

	(void)buf;
	grnam_calls++;
	*result = NULL;
	if (fault_group && !strcmp(name, fault_group)) {
		if (fault == FAULT_GRNAM) {
			fault_hits++;
			return EMFILE;
		}
		if (fault == FAULT_GRNAM_RETRY ||
		    fault == FAULT_GRNAM_RETRY_OOM) {
			if (!fault_hits++) {
				first_buflen = buflen;
				fail_malloc = fault == FAULT_GRNAM_RETRY_OOM;
				return ERANGE;
			}
			assert(buflen == 2 * first_buflen);
		}
	}
	static char dave[] = "dave";
	static char *confined_members[] = { dave, NULL };

	memset(grp, 0, sizeof(*grp));
	if (!strcmp(name, "staff")) {
		grp->gr_gid = GID_STAFF;
	} else if (!strcmp(name, "confined")) {
		grp->gr_gid = GID_CONFINED;
		grp->gr_mem = confined_members;
	} else {
		return 0;
	}
	*result = grp;
	return 0;
}

/*
 * alice: primary group staff, also in confined; anyone else: primary only.
 * dave, who has no passwd entry, is also in confined, and is listed as a
 * member of it.
 */
int __wrap_getgrouplist(const char *user, gid_t group, gid_t *groups,
			int *ngroups)
{
	gid_t list[2] = { group, GID_CONFINED };
	int n = strcmp(user, "alice") && strcmp(user, "dave") ? 1 : 2;

	if (fault == FAULT_LIST_NO_COUNT) {
		fault_hits++;
		errno = ENOMEM;
		return -1;
	}
	if (fault == FAULT_LIST_PARTIAL) {
		fault_hits++;
		n = 1;
	}
	if (fault == FAULT_LIST_OOM && !groups)
		fail_calloc = 1;
	if (fault == FAULT_LIST_GROWN && groups) {
		fault_hits++;
		n = *ngroups + 1;
	}
	if (*ngroups < n) {
		*ngroups = n;
		return -1;
	}
	memcpy(groups, list, n * sizeof(*groups));
	*ngroups = n;
	return n;
}

void *__wrap_malloc(size_t size)
{
	if (fail_malloc) {
		fail_malloc = 0;
		fault_hits++;
		errno = ENOMEM;
		return NULL;
	}
	return __real_malloc(size);
}

void *__wrap_calloc(size_t nmemb, size_t size)
{
	if (fail_calloc) {
		fail_calloc = 0;
		fault_hits++;
		errno = ENOMEM;
		return NULL;
	}
	return __real_calloc(nmemb, size);
}

static void put_file(const char *path, const char *text)
{
	FILE *fp = fopen(path, "w");

	assert(fp);
	assert(fputs(text, fp) >= 0);
	assert(fclose(fp) == 0);
}

/*
 * Look up name with the given fault injected for group.  A NULL seuser
 * means the lookup must fail with error and leave the results untouched.
 */
static void run_case(int api, const char *name, enum fault how,
		     const char *group, const char *seuser, const char *level,
		     int error, unsigned int lookups)
{
	char *sentinel = (char *)&cases;
	char *r_seuser = sentinel, *r_level = sentinel;
	int rc;

	fault = how;
	fault_group = group;
	grnam_calls = fault_hits = 0;
	errno = ERANGE;
	if (api == 0)
		rc = getseuserbyname(name, &r_seuser, &r_level);
	else
		rc = getseuser(name, "login", &r_seuser, &r_level);
	assert(!fail_malloc && !fail_calloc);
	assert(grnam_calls == lookups);
	if (seuser) {
		assert(rc == 0);
		/* A lookup that succeeds does not clear errno. */
		assert(how != FAULT_NONE || errno != 0);
		assert(!strcmp(r_seuser, seuser));
		if (level)
			assert(r_level && !strcmp(r_level, level));
		else
			assert(!r_level);
		free(r_seuser);
		free(r_level);
	} else {
		assert(fault_hits);
		assert(rc == -1);
		assert(errno == error);
		assert(r_seuser == sentinel && r_level == sentinel);
	}
	cases++;
}

int main(void)
{
	char root[] = "/tmp/selinux-seuser-group-XXXXXX";
	char seusers[256];
	/* libsemanage sorts seusers by name: groups, default, then users. */
	const char *group_first = "%confined:group_u:s0\n"
				  "__default__:default_u:s0-s0:c0.c1023\n"
				  "carol:carol_u:s0:c1\n";

	assert(mkdtemp(root));
	assert(snprintf(seusers, sizeof(seusers), "%s/seusers", root) > 0);
	assert(selinux_set_policy_root(root) == 0);

	selinux_set_callback(SELINUX_CB_LOG, (union selinux_callback){
						     .func_log = log_callback,
					     });

	for (int api = 0; api < 2; api++) {
		put_file(seusers, group_first);

		/* Working lookups: member, non-member, buffer retry. */
		run_case(api, "alice", FAULT_NONE, NULL, "group_u", "s0", 0, 1);
		run_case(api, "bob", FAULT_NONE, NULL, "default_u",
			 "s0-s0:c0.c1023", 0, 1);
		run_case(api, "alice", FAULT_GRNAM_RETRY, "confined", "group_u",
			 "s0", 0, 2);

		/* Membership unknown: fail, whoever is asked about. */
		run_case(api, "alice", FAULT_GRNAM, "confined", NULL, NULL,
			 EMFILE, 1);
		run_case(api, "bob", FAULT_GRNAM, "confined", NULL, NULL,
			 EMFILE, 1);
		run_case(api, "alice", FAULT_GRNAM_RETRY_OOM, "confined", NULL,
			 NULL, ENOMEM, 1);
		run_case(api, "alice", FAULT_LIST_NO_COUNT, NULL, NULL, NULL,
			 ENOMEM, 1);
		run_case(api, "alice", FAULT_LIST_OOM, NULL, NULL, NULL, ENOMEM,
			 1);
		run_case(api, "alice", FAULT_LIST_GROWN, NULL, NULL, NULL,
			 EAGAIN, 1);

		/*
		 * A listed member whose group list lacks the group, or cannot
		 * be read, gets neither mapping: either may be the wrong one.
		 * A member who is only in the group list (alice) is not a
		 * conflict, but if the list lacks the group nothing shows it.
		 */
		run_case(api, "dave", FAULT_NONE, NULL, "group_u", "s0", 0, 1);
		logged = 0;
		run_case(api, "dave", FAULT_LIST_PARTIAL, NULL, NULL, NULL, EIO,
			 1);
		assert(logged == 1);
		run_case(api, "dave", FAULT_LIST_NO_COUNT, NULL, NULL, NULL,
			 ENOMEM, 1);
		run_case(api, "alice", FAULT_LIST_PARTIAL, NULL, "default_u",
			 "s0-s0:c0.c1023", 0, 1);

		/* Primary group unknown: no group can be ruled out. */
		run_case(api, "alice", FAULT_PWNAM_RETRY, NULL, "group_u", "s0",
			 0, 1);
		run_case(api, "alice", FAULT_PWNAM, NULL, NULL, NULL, EIO, 0);
		run_case(api, "bob", FAULT_PWNAM, NULL, NULL, NULL, EIO, 0);
		run_case(api, "bob", FAULT_PWNAM_RETRY_OOM, NULL, NULL, NULL,
			 ENOMEM, 0);

		/* An entry for the user itself needs no group. */
		run_case(api, "carol", FAULT_GRNAM, "confined", "carol_u",
			 "s0:c1", 0, 1);
		run_case(api, "carol", FAULT_PWNAM, NULL, "carol_u", "s0:c1", 0,
			 0);

		put_file(seusers, "%confined:group_u:s0\n"
				  "__default__:default_u:s0\n"
				  "dave:dave_u:s0\n");
		run_case(api, "dave", FAULT_LIST_PARTIAL, NULL, "dave_u", "s0",
			 0, 1);

		/* A group that does not exist is skipped, not an error. */
		put_file(seusers, "%missing:missing_u:s0\n"
				  "%confined:group_u:s0\n"
				  "__default__:default_u:s0\n");
		run_case(api, "alice", FAULT_NONE, NULL, "group_u", "s0", 0, 2);
		run_case(api, "bob", FAULT_NONE, NULL, "default_u", "s0", 0, 2);

		/* The first matching group wins; later ones are not read. */
		put_file(seusers, "%staff:staff_u:s0\n"
				  "%confined:group_u:s0\n"
				  "__default__:default_u:s0\n");
		run_case(api, "alice", FAULT_GRNAM, "confined", "staff_u", "s0",
			 0, 1);
		/* So does a user whose primary group it is. */
		run_case(api, "alice", FAULT_LIST_NO_COUNT, NULL, "staff_u",
			 "s0", 0, 1);
		run_case(api, "bob", FAULT_GRNAM, "confined", NULL, NULL,
			 EMFILE, 2);

		/* A later group must not stand in for the unknown one. */
		put_file(seusers, "%confined:group_u:s0\n"
				  "%staff:staff_u:s0\n"
				  "__default__:default_u:s0\n");
		run_case(api, "alice", FAULT_NONE, NULL, "group_u", "s0", 0, 1);
		run_case(api, "alice", FAULT_GRNAM, "confined", NULL, NULL,
			 EMFILE, 1);

		/* Nor the Linux user name when there is no default. */
		put_file(seusers, "%confined:group_u:s0\n");
		run_case(api, "bob", FAULT_NONE, NULL, "bob", NULL, 0, 1);
		run_case(api, "bob", FAULT_GRNAM, "confined", NULL, NULL,
			 EMFILE, 1);

		/* Without group entries the primary group is not needed. */
		put_file(seusers, "__default__:default_u:s0\n");
		run_case(api, "alice", FAULT_PWNAM, NULL, "default_u", "s0", 0,
			 0);
	}

	assert(unlink(seusers) == 0);
	assert(rmdir(root) == 0);
	printf("PASS %u seuser group lookup cases\n", cases);
	return 0;
}
