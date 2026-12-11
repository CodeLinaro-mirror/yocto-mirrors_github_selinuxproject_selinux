/* SPDX-License-Identifier: CC0-1.0 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#undef NDEBUG
#include <assert.h>
#include <ftw.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <semanage/semanage.h>

#define STORE "/store/targeted/active/modules"
#define RO_STORE "/vendor/targeted/active/modules"
#define MODULE_NAME "payroll"

static char root[] = "/tmp/semanage-stale-disabled-XXXXXX";
static char cil[] = "(type payroll_t)\n";

static int remove_entry(const char *path, const struct stat *sb, int flag,
			struct FTW *ftw)
{
	(void)sb;
	(void)flag;
	(void)ftw;
	return remove(path);
}

static void remove_tree(const char *relative)
{
	char path[PATH_MAX];
	struct stat sb;

	snprintf(path, sizeof(path), "%s%s", root, relative);
	if (lstat(path, &sb) == 0)
		assert(nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS) == 0);
}

/* Create @relative below the test root, with every missing parent. */
static void write_file(const char *relative, const char *text)
{
	char path[PATH_MAX];
	FILE *fp;
	char *p;

	snprintf(path, sizeof(path), "%s%s", root, relative);
	for (p = path + strlen(root) + 1; (p = strchr(p, '/')); p++) {
		*p = '\0';
		assert(mkdir(path, 0700) == 0 || access(path, F_OK) == 0);
		*p = '/';
	}
	fp = fopen(path, "w");
	assert(fp);
	assert(fputs(text, fp) >= 0);
	assert(fclose(fp) == 0);
}

static int warned;

#ifdef __GNUC__
__attribute__((format(printf, 3, 4)))
#endif
static void check_message(void *arg, semanage_handle_t *sh, const char *fmt,
			  ...)
{
	char msg[512];
	va_list ap;

	(void)arg;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	if (semanage_msg_get_level(sh) == SEMANAGE_MSG_WARN &&
	    strstr(msg, MODULE_NAME " module will be disabled after install"))
		warned = 1;
}

/* The transaction has the language file that the installation writes. */
static void check_lang_ext(uint16_t priority)
{
	char path[PATH_MAX], text[8] = "";
	FILE *fp;

	snprintf(path, sizeof(path),
		 "%s/store/targeted/tmp/modules/%u/" MODULE_NAME "/lang_ext",
		 root, priority);
	fp = fopen(path, "r");
	assert(fp);
	assert(fgets(text, sizeof(text), fp));
	assert(!strcmp(text, "cil"));
	assert(fclose(fp) == 0);
}

/*
 * Install MODULE_NAME with the default enabled status at @priority on
 * top of the stores as they are on disk and return the status it ends
 * up with in the transaction, which is then dropped.
 */
static int install_default(uint16_t priority)
{
	semanage_module_key_t *modkey = NULL;
	semanage_handle_t *sh;
	int enabled = -1;

	sh = semanage_handle_create();
	assert(sh);
	semanage_msg_set_callback(sh, check_message, NULL);
	warned = 0;
	semanage_set_create_store(sh, 1);
	semanage_set_reload(sh, 0);
	semanage_set_store_root(sh, "/store");
	semanage_select_store(sh, "targeted", SEMANAGE_CON_DIRECT);
	assert(semanage_connect(sh) >= 0);
	assert(semanage_begin_transaction(sh) >= 0);

	assert(semanage_set_default_priority(sh, priority) == 0);
	assert(semanage_module_install(sh, cil, strlen(cil), MODULE_NAME,
				       "cil") == 0);

	check_lang_ext(priority);

	assert(semanage_module_key_create(sh, &modkey) == 0);
	assert(semanage_module_key_set_name(sh, modkey, MODULE_NAME) == 0);
	assert(semanage_module_get_enabled(sh, modkey, &enabled) == 0);
	assert(semanage_module_key_destroy(sh, modkey) == 0);
	free(modkey);

	assert(semanage_disconnect(sh) >= 0);
	semanage_handle_destroy(sh);

	remove_tree("/store");
	remove_tree("/vendor");
	/* It is announced if the module ends up disabled. */
	assert(warned == !enabled);
	return enabled;
}

int main(void)
{
	assert(mkdtemp(root));
	write_file("/etc/selinux/semanage.conf", "ro-store-root = /vendor\n");
	assert(semanage_set_root(root) == 0);

	/* No module of that name anywhere: installed enabled. */
	assert(install_default(400) == 1);

	/*
	 * A read-only store module was disabled and the read-only store
	 * has since dropped it. Only the disabled file is left in the
	 * writable store, and it must not disable a newly installed module.
	 */
	write_file(STORE "/disabled/" MODULE_NAME, "");
	assert(install_default(400) == 1);

	/* A disabled read-only store module is overridden: stays disabled. */
	write_file(RO_STORE "/100/" MODULE_NAME "/cil", cil);
	write_file(RO_STORE "/100/" MODULE_NAME "/lang_ext", "cil");
	write_file(STORE "/disabled/" MODULE_NAME, "");
	assert(install_default(400) == 0);

	/* A disabled writable store module is replaced: stays disabled. */
	write_file(STORE "/400/" MODULE_NAME "/cil", cil);
	write_file(STORE "/400/" MODULE_NAME "/lang_ext", "cil");
	write_file(STORE "/disabled/" MODULE_NAME, "");
	assert(install_default(400) == 0);

	/* ... also when it is installed at another priority. */
	write_file(STORE "/400/" MODULE_NAME "/cil", cil);
	write_file(STORE "/400/" MODULE_NAME "/lang_ext", "cil");
	write_file(STORE "/disabled/" MODULE_NAME, "");
	assert(install_default(100) == 0);

	/*
	 * The same if the language file of the disabled module is missing or
	 * empty: the installation repairs it, but does not enable the module.
	 * With a read-only store root, a directory with nothing but a CIL file
	 * can also be the cache of a module that is gone from there. This
	 * cannot be told apart, so the module stays disabled there as well.
	 */
	for (int layered = 0; layered < 2; layered++) {
		write_file("/etc/selinux/semanage.conf",
			   layered ? "ro-store-root = /vendor\n" :
				     "module-store = direct\n");
		for (int lang_ext = 0; lang_ext < 3; lang_ext++) {
			write_file(STORE "/400/" MODULE_NAME "/cil", cil);
			if (lang_ext)
				write_file(STORE "/400/" MODULE_NAME
						 "/lang_ext",
					   lang_ext == 1 ? "" : "cil");
			write_file(STORE "/disabled/" MODULE_NAME, "");
			assert(install_default(400) == 0);

			/* Without the disabled file it stays enabled. */
			write_file(STORE "/400/" MODULE_NAME "/cil", cil);
			if (lang_ext)
				write_file(STORE "/400/" MODULE_NAME
						 "/lang_ext",
					   lang_ext == 1 ? "" : "cil");
			assert(install_default(400) == 1);
		}
		/* Only the disabled file is left. */
		write_file(STORE "/disabled/" MODULE_NAME, "");
		assert(install_default(400) == 1);
	}

	remove_tree("");
	printf("Stale disabled module files: 19 cases passed.\n");
	return 0;
}
