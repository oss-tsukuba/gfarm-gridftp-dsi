/*
 * Globus GridFTP Server DSI for Gfarm File System
 *
 * Copyright (c) 1999-2006 University of Chicago
 *
 * Copyright (c) 2009 University of Tsukuba.  All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "config.h"
#include "globus_gridftp_server.h"
#include "version.h"

#include <libgen.h>
#include <pwd.h>
#include <grp.h>
#include <ctype.h>

#undef PACKAGE_NAME
#undef PACKAGE_STRING
#undef PACKAGE_TARNAME
#undef PACKAGE_VERSION
#define GFARM_USE_GSSAPI
#include <gfarm/gfarm.h>

#include "gfm_client_internal.h"

static globus_version_t local_version = {
	MAJOR_VERSION, /* major version number */
	MINOR_VERSION, /* minor version number */
	BUILD_TIMESTAMP,
	BRANCH_ID /* branch ID */
};

typedef struct globus_l_gfs_gfarm_handle_s {
	int concurrency;
	globus_size_t block_size;
	globus_bool_t buffers_initialized;
	globus_byte_t **buffers;

	globus_mutex_t mutex;
	GFS_File gf;
	globus_off_t offset;
	globus_bool_t done;
	globus_bool_t eof;
	int concurrency_count;
	globus_off_t read_len;  /* not use */
	globus_result_t save_result;
	char *path;
	time_t mtime;
} globus_l_gfs_gfarm_handle_t;

#define DSI_BLOCKSIZE   "GFARM_DSI_BLOCKSIZE"
#define DSI_CONCURRENCY "GFARM_DSI_CONCURRENCY"

#define GFS_STAT_COUNT_CHECK 100
#define GFS_STAT_COUNT_MAX 1000
#define GFS_STAT_TIME 10

static void str_upper_inplace(char *s)
{
	if (!s)
		return;

	while (*s) {
		*s = (char)toupper((unsigned char)*s);
		s++;
	}
}

/*************************************************************************
 *  start
 *  -----
 *  This function is called when a new session is initialized, ie a user
 *  connectes to the server.  This hook gives the dsi an oppertunity to
 *  set internal state that will be threaded through to all other
 *  function calls associated with this session.  And an oppertunity to
 *  reject the user.
 *
 *  finished_info.info.session.session_arg should be set to an DSI
 *  defined data structure.  This pointer will be passed as the void *
 *  user_arg parameter to all other interface functions.
 *
 *  NOTE: at nice wrapper function should exist that hides the details
 *        of the finished_info structure, but it currently does not.
 *        The DSI developer should jsut follow this template for now
 ************************************************************************/
static void
globus_l_gfs_gfarm_start(
	globus_gfs_operation_t op,
	globus_gfs_session_info_t *session_info)
{
	globus_l_gfs_gfarm_handle_t *gfarm_handle;
	globus_gfs_finished_info_t finished_info;
	gfarm_error_t e;

	/* to get checksum algorithm name */
	struct gfm_connection *gfm_server = NULL;
	const char *path = ".";
	const char *config_name = "digest";
	size_t bufsize = 2048;
	char *buffer = NULL;
	char cksm[64];
	int cksm_len = 0;
	int priority = 10;

	GlobusGFSName(globus_l_gfs_gfarm_start);

	memset(&finished_info, '\0', sizeof(globus_gfs_finished_info_t));
	finished_info.type = GLOBUS_GFS_OP_SESSION_START;
	finished_info.info.session.username = session_info->username;
	finished_info.info.session.home_dir = "/";
	finished_info.result = GLOBUS_SUCCESS;

	gfarm_handle = (globus_l_gfs_gfarm_handle_t *)
		globus_malloc(sizeof(globus_l_gfs_gfarm_handle_t));
	if (gfarm_handle == NULL) {
		finished_info.result = GlobusGFSErrorMemory("gfarm_handle");
		goto error;
	}
	finished_info.info.session.session_arg = gfarm_handle;

	globus_mutex_init(&gfarm_handle->mutex, NULL);
	gfarm_handle->buffers_initialized = GLOBUS_FALSE;
	gfarm_handle->path = NULL;

	e = gfarm_initialize(NULL, NULL);
	if (e != GFARM_ERR_NO_ERROR) {
		finished_info.result =
			GlobusGFSErrorSystemError(
				"gfarm_initialize",
				gfarm_error_to_errno(e));
		goto error;
	}
	gfarm_gsi_client_cred_set(session_info->del_cred);
	globus_gfs_log_message(
		GLOBUS_GFS_LOG_INFO,
		"[gfarm-dsi] gfarm_gsi_client_cred_name: %s\n",
		gfarm_gsi_client_cred_name());

	/* Get checksum algorithm name ("digest") from gfmd */
	e = gfm_client_connection_and_process_acquire_by_path(
		path, &gfm_server);
	if (e != GFARM_ERR_NO_ERROR) {
		finished_info.result =
			GlobusGFSErrorSystemError(
		"gfm_client_connection_and_process_acquire_by_path",
		gfarm_error_to_errno(e));
		goto error;
	}
	buffer = globus_malloc(bufsize);
	if (buffer == NULL) {
		finished_info.result = GlobusGFSErrorMemory("buffer");
		goto error;
	}
	e = gfm_client_config_name_to_string(
		gfm_server, config_name, buffer, bufsize);
	if (e != GFARM_ERR_NO_ERROR) {
		finished_info.result =
			GlobusGFSErrorSystemError(
				"gfm_client_config_name_to_string",
				gfarm_error_to_errno(e));
		goto error;
	}
	str_upper_inplace(buffer);
	/* Append one checksum entry in the format "ALGO:PRIORITY;" */
	cksm_len = snprintf(cksm, sizeof cksm, "%s:%d;", buffer, priority);
	if (cksm_len < 0 || cksm_len >= (int)sizeof cksm) {
		finished_info.result = GlobusGFSErrorGeneric(
				"Failed to get checksum algorithm name");
		goto error;
	}
	globus_gridftp_server_set_checksum_support(op, cksm);

error:
	if (gfm_server)
		gfm_client_connection_free(gfm_server);
	if (buffer)
		free(buffer);
	globus_gridftp_server_operation_finished(
		op, finished_info.result, &finished_info);
}

/*************************************************************************
 *  destroy
 *  -------
 *  This is called when a session ends, ie client quits or disconnects.
 *  The dsi should clean up all memory they associated wit the session
 *  here.
 ************************************************************************/
static void buffers_destroy(globus_l_gfs_gfarm_handle_t *gfarm_handle);

static void
globus_l_gfs_gfarm_destroy(void *user_arg)
{
	globus_l_gfs_gfarm_handle_t *gfarm_handle;

	gfarm_handle = (globus_l_gfs_gfarm_handle_t *) user_arg;

	globus_mutex_destroy(&gfarm_handle->mutex);
	buffers_destroy(gfarm_handle);

	globus_free(gfarm_handle);
	gfarm_terminate();
}

/*************************************************************************
 *  stat
 *  ----
 *  This interface function is called whenever the server needs
 *  information about a given file or resource.  It is called then an
 *  LIST is sent by the client, when the server needs to verify that
 *  a file exists and has the proper permissions, etc.
 ************************************************************************/
#define NOBODY_UID	65535
#define NOBODY_GID	65535

static uid_t
get_uid(const char *path, char *user)
{
	struct passwd *pwd;
	char *luser;

	if (gfarm_global_to_local_username_by_url(path, user, &luser)
	    == GFARM_ERR_NO_ERROR) {
		pwd = getpwnam(luser);
		free(luser);
		if (pwd != NULL)
			return (pwd->pw_uid);
	}
	/* cannot conver to a local account */
	return (NOBODY_UID);
}

static int
get_gid(const char *path, char *group)
{
	struct group *grp;
	char *lgroup;

	if (gfarm_global_to_local_groupname_by_url(path, group, &lgroup)
	    == GFARM_ERR_NO_ERROR) {
		grp = getgrnam(lgroup);
		free(lgroup);
		if (grp != NULL)
			return (grp->gr_gid);
	}
	/* cannot conver to a local group */
	return (NOBODY_GID);
}

static int
get_nlink(struct gfs_stat *st)
{
	return (st->st_nlink);
}

static void
stat_array_copy(const char *path, globus_gfs_stat_t *dst, struct gfs_stat *src)
{
	dst->ino = src->st_ino;
	dst->mode = src->st_mode;
	dst->nlink = get_nlink(src);
	dst->uid = get_uid(path, src->st_user);
	dst->gid = get_gid(path, src->st_group);
	dst->size = src->st_size;
	dst->atime = src->st_atimespec.tv_sec;
	dst->mtime = src->st_mtimespec.tv_sec;
	dst->ctime = src->st_ctimespec.tv_sec;
}

static void
stat_array_destroy(globus_gfs_stat_t *stat_array, int stat_count)
{
	int i;

	if (stat_array == NULL) {
		return;
	}
	for (i = 0; i < stat_count; i++) {
		if (stat_array[i].name != NULL) {
			globus_free(stat_array[i].name);
		}
		if (stat_array[i].symlink_target != NULL) {
			globus_free(stat_array[i].symlink_target);
		}
	}
	globus_free(stat_array);
}

static gfarm_error_t
stat_array_set(
	globus_gfs_stat_t *stat_array,
	const char *path, const char *name)
{
	struct gfs_stat st;
	gfarm_error_t e;

	stat_array->symlink_target = NULL;
	e = gfs_lstat_cached(path, &st);
	if (e != GFARM_ERR_NO_ERROR) {
		stat_array->name = NULL;
		return (e);
	}
	stat_array_copy(path, &stat_array[0], &st);
	stat_array->name = strdup(name);
	gfs_stat_free(&st);
	return (GFARM_ERR_NO_ERROR);
}

static void
globus_l_gfs_gfarm_stat(
	globus_gfs_operation_t op,
	globus_gfs_stat_info_t *stat_info, void *user_arg)
{
	globus_gfs_stat_t  *stat_array = NULL;
	int stat_count = 0;
	int stat_limit_check = GFS_STAT_COUNT_CHECK;
	time_t stat_limit_time = 0;
	/* globus_l_gfs_gfarm_handle_t *gfarm_handle */
	globus_result_t result;
	gfarm_error_t e;
	struct gfs_stat st;
	char *path;
	int is_dir;
	GFS_Dir dp;
	struct gfs_dirent *de;
	gfarm_error_t e2;
	int array_size = 4;
	GlobusGFSName(globus_l_gfs_gfarm_stat);

	stat_limit_time = time(NULL) + GFS_STAT_TIME;

	/* gfarm_handle = (globus_l_gfs_gfarm_handle_t *) user_arg; */
	path = stat_info->pathname;

	e = gfs_lstat_cached(path, &st);
	if (e != GFARM_ERR_NO_ERROR) {
		result = GlobusGFSErrorSystemError(
			"gfs_lstat",
			gfarm_error_to_errno(e));
		goto error;
	}
#if 0
	if (GFARM_S_ISLNK(st.st_mode)) {
		/* XXX replace st from gfs_stat() */
	}
#endif
	is_dir = GFARM_S_ISDIR(st.st_mode);
	gfs_stat_free(&st);
	if (!is_dir || stat_info->file_only) { /* stat */
		stat_array = (globus_gfs_stat_t *)
			globus_malloc(sizeof(globus_gfs_stat_t));
		if (stat_array == NULL) {
			result = GlobusGFSErrorMemory("stat_array");
			goto error;
		}
		stat_count = 1;
		e = stat_array_set(&stat_array[0], path, basename(path));
		if (e != GFARM_ERR_NO_ERROR) {
			result = GlobusGFSErrorSystemError(
				"gfs_stat",
				gfarm_error_to_errno(e));
			goto error;
		}
		goto end; /* success */
	}
	/* list */
	e = gfs_opendir_caching(path, &dp);
	if (e != GFARM_ERR_NO_ERROR) {
		result = GlobusGFSErrorSystemError(
			"gfs_opendir",
			gfarm_error_to_errno(e));
		goto error;
	}
	while ((e = gfs_readdir(dp, &de)) == GFARM_ERR_NO_ERROR &&
	       de != NULL) {
		char child[MAXPATHLEN];

		stat_count++;
		if (stat_array == NULL) {
			stat_array = (globus_gfs_stat_t *)
				globus_malloc(sizeof(globus_gfs_stat_t)
					      * array_size);
		} else if (stat_count > array_size) {
			array_size = array_size * 2;
			globus_gfs_stat_t *tmp =
				(globus_gfs_stat_t *)
				globus_realloc(stat_array,
					       sizeof(globus_gfs_stat_t)
					       * array_size);
			if (tmp == NULL) {
				globus_free(stat_array);
			}
			stat_array = tmp;
		}
		if (stat_array == NULL) {
			result = GlobusGFSErrorMemory("stat_array");
			gfs_closedir(dp);
			stat_count--;
			goto error;
		}
		snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
		child[MAXPATHLEN - 1] = '\0';
		e = stat_array_set(&stat_array[stat_count-1],
				   child, de->d_name);
		if (e != GFARM_ERR_NO_ERROR) {
			result = GlobusGFSErrorSystemError(
				"gfs_stat",
				gfarm_error_to_errno(e));
			goto error;
		}

		if (stat_count >= stat_limit_check) {
			time_t tmp_time;

			tmp_time = time(NULL);
			if (tmp_time >= stat_limit_time ||
				stat_count >= GFS_STAT_COUNT_MAX) {
				globus_gridftp_server_finished_stat_partial(
				op, GLOBUS_SUCCESS, stat_array, stat_count);
				stat_array_destroy(stat_array, stat_count);
				stat_array = NULL;
				stat_count = 0;
				array_size = 4;
				stat_limit_time = tmp_time + GFS_STAT_TIME;
			}
			stat_limit_check = stat_count + GFS_STAT_COUNT_CHECK;
		}
	}
	e2 = gfs_closedir(dp);
	if (e == GFARM_ERR_NO_ERROR)
		e = e2;
	if (e != GFARM_ERR_NO_ERROR) {
		result = GlobusGFSErrorSystemError(
			"gfs_readdir",
			gfarm_error_to_errno(e));
		goto error;
	}
end:
	globus_gridftp_server_finished_stat(
		op, GLOBUS_SUCCESS, stat_array, stat_count);
	stat_array_destroy(stat_array, stat_count);
	return;
error:
	globus_gridftp_server_finished_stat(op, result, NULL, 0);
	stat_array_destroy(stat_array, stat_count);
	return;
}

/*************************************************************************
 *  command
 *  -------
 *  This interface function is called when the client sends a 'command'.
 *  commands are such things as mkdir, remdir, delete.  The complete
 *  enumeration is below.
 *
 *  To determine which command is being requested look at:
 *      cmd_info->command
 *
 *      GLOBUS_GFS_CMD_MKD = 1,
 *      GLOBUS_GFS_CMD_RMD,
 *      GLOBUS_GFS_CMD_DELE,
 *      GLOBUS_GFS_CMD_RNTO,
 *      GLOBUS_GFS_CMD_RNFR,
 *      GLOBUS_GFS_CMD_CKSM,
 *      GLOBUS_GFS_CMD_SITE_CHMOD,
 *      GLOBUS_GFS_CMD_SITE_DSI
 ************************************************************************/
static void
uncache(const char *p)
{
	gfs_stat_cache_purge(p);
}

static void
uncache_parent(const char *path)
{
	char *p = strdup(path), *b;

	if (p == NULL) /* XXX should report an error */
		return;

	b = (char *)gfarm_path_dir_skip(p); /* UNCONST */
	if (b > p && b[-1] == '/') {
		b[-1] = '\0';
		uncache(p);
	}
	free(p);
}

static globus_result_t
gfarm_mkdir(globus_gfs_operation_t op, const char *pathname)
{
	gfarm_error_t e;
	mode_t um;
	GlobusGFSName(gfarm_mkdir);

	um = umask(0022);
	umask(um);
	e = gfs_mkdir(pathname, 0777 & ~um);
	if (e != GFARM_ERR_NO_ERROR) {
		return (GlobusGFSErrorSystemError("gfs_mkdir",
		    gfarm_error_to_errno(e)));
	}
	uncache_parent(pathname);
	return (GLOBUS_SUCCESS);
}

static globus_result_t
gfarm_rmdir(globus_gfs_operation_t op, const char *pathname)
{
	gfarm_error_t e;
	GlobusGFSName(gfarm_rmdir);

	e = gfs_rmdir(pathname);
	if (e != GFARM_ERR_NO_ERROR) {
		return (GlobusGFSErrorSystemError("gfs_rmdir",
		    gfarm_error_to_errno(e)));
	}
	uncache(pathname);
	uncache_parent(pathname);
	return (GLOBUS_SUCCESS);
}

static globus_result_t
gfarm_delete(globus_gfs_operation_t op, const char *pathname)
{
	gfarm_error_t e;
	GlobusGFSName(gfarm_delete);

	e = gfs_unlink(pathname);
	if (e != GFARM_ERR_NO_ERROR) {
		return (GlobusGFSErrorSystemError("gfs_unlink",
		    gfarm_error_to_errno(e)));
	}
	uncache(pathname);
	uncache_parent(pathname);
	return (GLOBUS_SUCCESS);
}

#ifdef USE_GLOBUS_GFS_CMD_SITE_RDEL
static gfarm_error_t
is_valid_dir(char *file, struct gfs_stat *st, void *arg)
{
	const char *f = gfarm_url_dir_skip(file);

	if (f[0] == '.' && (f[1] == '\0' || (f[1] == '.' && f[2] == '\0')))
		return (GFARM_ERR_INVALID_ARGUMENT);
	return (GFARM_ERR_NO_ERROR);
}

static gfarm_error_t
remove_file(char *file, struct gfs_stat *st, void *arg)
{
	gfarm_error_t e = GFARM_ERR_NO_ERROR;

	if (!GFARM_S_ISREG(st->st_mode))
		return (e);

	e = gfs_unlink(file);
	if (e == GFARM_ERR_NO_SUCH_FILE_OR_DIRECTORY ||
	     e == GFARM_ERR_NO_SUCH_OBJECT)
		e = GFARM_ERR_NO_ERROR;
	if (e != GFARM_ERR_NO_ERROR) {
		globus_gfs_log_message(
		    GLOBUS_GFS_LOG_ERR,
		    "gfs_unlink: %s\n",
		    gfarm_error_string(e));
	}
	return (e);
}

static gfarm_error_t
remove_dir(char *dir, struct gfs_stat *st, void *arg)
{
	gfarm_error_t e = GFARM_ERR_NO_ERROR;

	e = gfs_rmdir(dir);
	if (e == GFARM_ERR_NO_SUCH_FILE_OR_DIRECTORY)
		e = GFARM_ERR_NO_ERROR;
	if (e != GFARM_ERR_NO_ERROR) {
		globus_gfs_log_message(
		    GLOBUS_GFS_LOG_ERR,
		    "gfs_rmdir: %s\n",
		    gfarm_error_string(e));
	}
	return (e);
}

/* XXX FIXME: INTERNAL FUNCTION SHOULD NOT BE USED */
extern gfarm_error_t
gfarm_foreach_directory_hierarchy(
	gfarm_error_t (*op_file)(char *, struct gfs_stat *, void *),
	gfarm_error_t (*op_dir1)(char *, struct gfs_stat *, void *),
	gfarm_error_t (*op_dir2)(char *, struct gfs_stat *, void *),
	char *file, void *arg);

static globus_result_t
gfarm_delete_recursive(globus_gfs_operation_t op, const char *pathname)
{
	gfarm_error_t e;
	GlobusGFSName(gfarm_delete_recursive);

	/* XXX FIXME: INTERNAL FUNCTION SHOULD NOT BE USED */
	e = gfarm_foreach_directory_hierarchy(remove_file,
	    is_valid_dir, remove_dir, (char *)pathname /* UNCONST */, NULL);
	if (e != GFARM_ERR_NO_ERROR) {
		return (GlobusGFSErrorSystemError(
		    "gfarm_delete_recursive:gfarm_foreach_directory_hierarchy",
		    gfarm_error_to_errno(e)));
	}
	uncache(pathname);
	uncache_parent(pathname);
	return (GLOBUS_SUCCESS);
}

#endif  /* USE_GLOBUS_GFS_CMD_SITE_RDEL */

/*
 * the error of gfs_pio_close().  the message has the Gfarm error string,
 * since the errno may not tell the reason, e.g. the close of a written
 * file fails with "close delayed until read-only mode is disabled"
 * (EINPROGRESS) in the read-only mode of gfmd since Gfarm 2.8.14.
 * in that case, what was written is usually reflected after the
 * read-only mode is disabled, but it is not guaranteed.
 */
static globus_result_t
gfarm_close_error(const char *diag, gfarm_error_t e)
{
	char msg[256];

	snprintf(msg, sizeof(msg), "%s: %s", diag, gfarm_error_string(e));
	return (GlobusGFSErrorSystemError(msg, gfarm_error_to_errno(e)));
}

#ifdef USE_GLOBUS_GFS_CMD_TRNC
static int
gfarm_truncate(globus_gfs_operation_t op, const char *pathname,
	globus_off_t size)
{
	gfarm_error_t e, e2;
	GFS_File gf;
	int flags = GFARM_FILE_WRONLY;

	if (size == 0)
		flags |= GFARM_FILE_TRUNC;
	e = gfs_pio_open(pathname, flags, &gf);
	if (e != GFARM_ERR_NO_ERROR) {
		return (GlobusGFSErrorSystemError(
		    "gfarm_truncate:gfs_pio_open",
		    gfarm_error_to_errno(e)));
	}
	e = gfs_pio_truncate(gf, size);
	e2 = gfs_pio_close(gf);
	if (e != GFARM_ERR_NO_ERROR) {
		return (GlobusGFSErrorSystemError(
		    "gfarm_truncate:gfs_pio_truncate",
		    gfarm_error_to_errno(e)));
	}
	if (e2 != GFARM_ERR_NO_ERROR)
		return (gfarm_close_error("gfarm_truncate:gfs_pio_close", e2));
	uncache(pathname);
	return (GLOBUS_SUCCESS);
}
#endif  /* USE_GLOBUS_GFS_CMD_TRNC */

static globus_result_t
gfarm_rename(globus_gfs_operation_t op, const char *from, const char *to)
{
	gfarm_error_t e;
	GlobusGFSName(gfarm_rename);

	e = gfs_rename(from, to);
	if (e != GFARM_ERR_NO_ERROR) {
		return (GlobusGFSErrorSystemError("gfs_rename",
		    gfarm_error_to_errno(e)));
	}
	uncache(from);
	uncache_parent(from);
	uncache(to);
	uncache_parent(to);
	return (GLOBUS_SUCCESS);
}

static globus_result_t
gfarm_chmod(globus_gfs_operation_t op, const char *pathname, mode_t mode)
{
	gfarm_error_t e;
	GlobusGFSName(gfarm_chmod);

	e = gfs_chmod(pathname, mode & 0777);
	if (e != GFARM_ERR_NO_ERROR) {
		return (GlobusGFSErrorSystemError("gfs_chmod",
		    gfarm_error_to_errno(e)));
	}
	uncache(pathname);
	return (GLOBUS_SUCCESS);
}

static globus_result_t
gfarm_chgrp(globus_gfs_operation_t op, const char *pathname,
	const char *group)
{
	gfarm_error_t e;
	GlobusGFSName(gfarm_chgrp);

	e = gfs_chown(pathname, NULL, group);
	if (e != GFARM_ERR_NO_ERROR) {
		return (GlobusGFSErrorSystemError("gfs_chown(NULL, group)",
		    gfarm_error_to_errno(e)));
	}
	uncache(pathname);
	return (GLOBUS_SUCCESS);
}

static globus_result_t
gfarm_utime(globus_gfs_operation_t op, const char *pathname, time_t modtime)
{
	gfarm_error_t e;
	struct gfarm_timespec gt[2];
	GlobusGFSName(gfarm_utime);

	/* atime */
	gt[0].tv_sec = time(NULL);
	gt[0].tv_nsec = 0;
	/* mtime */
	gt[1].tv_sec = modtime;
	gt[1].tv_nsec = 0;
	e = gfs_lutimes(pathname, gt);
	if (e != GFARM_ERR_NO_ERROR) {
		return (GlobusGFSErrorSystemError("gfs_lutimes",
		    gfarm_error_to_errno(e)));
	}
	uncache(pathname);
	return (GLOBUS_SUCCESS);
}

static globus_result_t
gfarm_symlink(globus_gfs_operation_t op, const char *reference_path,
	const char *pathname)
{
	gfarm_error_t e;
	GlobusGFSName(gfarm_chmod);

	e = gfs_symlink(reference_path, pathname);
	if (e != GFARM_ERR_NO_ERROR) {
		return (GlobusGFSErrorSystemError("gfs_symlink",
		    gfarm_error_to_errno(e)));
	}
	uncache_parent(pathname);
	return (GLOBUS_SUCCESS);
}

static globus_result_t
gfarm_cksum(globus_gfs_operation_t op, const char *pathname, const char *alg)
{
	struct gfs_stat_cksum c1, c2, *c1p = NULL, *c2p = NULL, *c;
	GFS_File gf;
	gfarm_error_t e;
	int type_mismatch;
	globus_result_t result = GLOBUS_FAILURE;
	GlobusGFSName(gfarm_cksum);

	e = gfs_stat_cksum(pathname, &c1);
	if (e != GFARM_ERR_NO_ERROR) {
		result = GlobusGFSErrorSystemError("gfs_stat_cksum",
		    gfarm_error_to_errno(e));
		goto error;
	}
	c1p = &c1;
	type_mismatch = strcasecmp(c1.type, alg);
#if 1
	if (type_mismatch) {
		result = GlobusGFSErrorGeneric(
			"gfarm_cksum(digest type mismatch)");
		goto error;
	}
#endif
	if (c1.len == 0 || type_mismatch) {
		e = gfs_pio_open(pathname, GFARM_FILE_RDONLY, &gf);
		if (e != GFARM_ERR_NO_ERROR) {
			result = GlobusGFSErrorSystemError("gfs_pio_open",
			    gfarm_error_to_errno(e));
			goto error;
		}
		e = gfs_pio_cksum(gf, alg, &c2);
		gfs_pio_close(gf);
		if (e != GFARM_ERR_NO_ERROR) {
			result = GlobusGFSErrorSystemError("gfs_pio_cksum",
			   gfarm_error_to_errno(e));
			goto error;
		}
		c2p = &c2;
		if (c2.len == 0) {
			result = GlobusGFSErrorGeneric(
				"gfs_stat_cksum(no checksum)");
			goto error;
		}
		c = &c2;
	} else {
		c = &c1;
	}
	result = GLOBUS_SUCCESS;
	globus_gridftp_server_finished_command(op, result, c->cksum);
error:
	gfs_stat_cksum_free(c1p);
	gfs_stat_cksum_free(c2p);
	return (result);
}

static void
globus_l_gfs_gfarm_command(
	globus_gfs_operation_t op,
	globus_gfs_command_info_t *cmd_info, void *user_arg)
{
	/* globus_l_gfs_gfarm_handle_t *gfarm_handle; */
	globus_result_t result;
	GlobusGFSName(globus_l_gfs_gfarm_command);

	/* gfarm_handle = (globus_l_gfs_gfarm_handle_t *) user_arg; */

	switch (cmd_info->command) {
	case GLOBUS_GFS_CMD_MKD:
		result = gfarm_mkdir(op, cmd_info->pathname);
		break;
	case GLOBUS_GFS_CMD_RMD:
		result = gfarm_rmdir(op, cmd_info->pathname);
		break;
	case GLOBUS_GFS_CMD_DELE:
		result = gfarm_delete(op, cmd_info->pathname);
		break;
	case GLOBUS_GFS_CMD_TRNC:
#ifdef USE_GLOBUS_GFS_CMD_TRNC  /* XXX not tested */
#warning "GLOBUS_GFS_CMD_TRNC is enabled"
		result = gfarm_truncate(
			op, cmd_info->pathname, cmd_info->cksm_offset);
#else
		result = GlobusGFSErrorNotImplemented();
#endif
		break;
	case GLOBUS_GFS_CMD_SITE_RDEL:
#ifdef USE_GLOBUS_GFS_CMD_SITE_RDEL  /* XXX not tested */
#warning "GLOBUS_GFS_CMD_SITE_RDEL is enabled"
		result = gfarm_delete_recursive(op, cmd_info->pathname);
#else
		result = GlobusGFSErrorNotImplemented();
#endif
		break;
	case GLOBUS_GFS_CMD_RNTO:
		result = gfarm_rename(
			op, cmd_info->rnfr_pathname, cmd_info->pathname);
		break;
	case GLOBUS_GFS_CMD_SITE_CHMOD:
		result = gfarm_chmod(
			op, cmd_info->pathname, cmd_info->chmod_mode);
		break;
	case GLOBUS_GFS_CMD_SITE_CHGRP:
		result = gfarm_chgrp(
			op, cmd_info->pathname, cmd_info->chgrp_group);
		break;
	case GLOBUS_GFS_CMD_SITE_UTIME:  /* MFMT */
		result = gfarm_utime(
			op, cmd_info->pathname, cmd_info->utime_time);
		break;
	case GLOBUS_GFS_CMD_SITE_SYMLINK:
		result = gfarm_symlink(
			op, cmd_info->from_pathname, cmd_info->pathname);
		break;
	case GLOBUS_GFS_CMD_CKSM:
		result = gfarm_cksum(op, cmd_info->pathname,
		    cmd_info->cksm_alg);
		if (result == GLOBUS_SUCCESS) {
			return;
		}
		/* error */
		break;
	default:
		result = GLOBUS_FAILURE;
		break;
	}

	globus_gridftp_server_finished_command(op, result, GLOBUS_NULL);
}

/*************************************************************************
 *  recv
 *  ----
 *  This interface function is called when the client requests that a
 *  file be transfered to the server.
 *
 *  To receive a file the following functions will be used in roughly
 *  the presented order.  They are doced in more detail with the
 *  gridftp server documentation.
 *
 *      globus_gridftp_server_begin_transfer();
 *      globus_gridftp_server_register_read();
 *      globus_gridftp_server_finished_transfer();
 *
 ************************************************************************/
static void
buffers_destroy(globus_l_gfs_gfarm_handle_t *gfarm_handle)
{
	int i;

	if (!gfarm_handle->buffers_initialized)
		return;

	for (i = 0; i < gfarm_handle->concurrency; i++) {
		if (gfarm_handle->buffers[i] != NULL)
			globus_free(gfarm_handle->buffers[i]);
	}
	globus_free(gfarm_handle->buffers);
	gfarm_handle->buffers_initialized = GLOBUS_FALSE;
}

static globus_result_t
buffers_initialize(
	globus_gfs_operation_t op, globus_l_gfs_gfarm_handle_t *gfarm_handle)
{
	globus_result_t result;
	int i;
	char *envstr;
	GlobusGFSName(buffers_initialize);

	if (gfarm_handle->buffers_initialized)
		return (GLOBUS_SUCCESS);

	envstr = getenv(DSI_BLOCKSIZE);
	if (envstr != NULL)
		gfarm_handle->block_size = atoi(envstr);
	else
		gfarm_handle->block_size = 0;
	envstr = getenv(DSI_CONCURRENCY);
	if (envstr != NULL)
		gfarm_handle->concurrency = atoi(envstr);
	else
		gfarm_handle->concurrency = 0;
	if (gfarm_handle->block_size <= 0) {
		gfarm_handle->block_size = gfarm_get_client_file_bufsize();
		if (gfarm_handle->block_size <= 0) {
			globus_gridftp_server_get_block_size(
				op, &gfarm_handle->block_size);
		}
	}
	if (gfarm_handle->concurrency <= 0)
		globus_gridftp_server_get_optimal_concurrency(
			op, &gfarm_handle->concurrency);
	globus_gfs_log_message(
		GLOBUS_GFS_LOG_INFO,
		"[gfarm-dsi] %s=%d\n", DSI_BLOCKSIZE,
		gfarm_handle->block_size);
	globus_gfs_log_message(
		GLOBUS_GFS_LOG_INFO,
		"[gfarm-dsi] %s=%d\n", DSI_CONCURRENCY,
		gfarm_handle->concurrency);

	gfarm_handle->buffers = (globus_byte_t **) globus_calloc(
		gfarm_handle->concurrency, sizeof(globus_byte_t *));
	if (gfarm_handle->buffers == NULL) {
		result = GlobusGFSErrorMemory("buffers");
		goto error;
	}
	for (i = 0; i < gfarm_handle->concurrency; i++) {
		gfarm_handle->buffers[i] = (globus_byte_t *) globus_malloc(
			sizeof(globus_byte_t) * gfarm_handle->block_size);
		if (gfarm_handle->buffers[i] == NULL) {
			result = GlobusGFSErrorMemory("buffer");
			i++;
			for (; i < gfarm_handle->concurrency; i++) {
				gfarm_handle->buffers[i] = NULL;
			}
			gfarm_handle->buffers_initialized = GLOBUS_TRUE;
			goto error;
		}
	}
	gfarm_handle->buffers_initialized = GLOBUS_TRUE;
	return (GLOBUS_SUCCESS);
error:
	buffers_destroy(gfarm_handle);
	return (result);
}

static void
gfarm_import_cb(
	globus_gfs_operation_t op,
	globus_result_t result,
	globus_byte_t *buffer,
	globus_size_t nbytes,
	globus_off_t offset,
	globus_bool_t eof,
	void *user_arg)
{
	globus_l_gfs_gfarm_handle_t *gfarm_handle;
	globus_off_t o;
	gfarm_error_t e = GFARM_ERR_NO_ERROR;
	int rv;
	GlobusGFSName(gfarm_read_cb);

	gfarm_handle = (globus_l_gfs_gfarm_handle_t *) user_arg;

	globus_mutex_lock(&gfarm_handle->mutex);
	if (gfarm_handle->done) {
		globus_mutex_unlock(&gfarm_handle->mutex);
		return;
	}
	if (result != GLOBUS_SUCCESS) {
		gfarm_handle->eof = GLOBUS_TRUE;
		goto finish;
	}
	if (nbytes == 0)
		goto skip;
	if (gfarm_handle->offset == 0 || gfarm_handle->offset != offset)
		e = gfs_pio_seek(gfarm_handle->gf, offset, GFARM_SEEK_SET, &o);
	if (e == GFARM_ERR_NO_ERROR)
		e = gfs_pio_write(gfarm_handle->gf, buffer, nbytes, &rv);
	if (e != GFARM_ERR_NO_ERROR) {
		result = GlobusGFSErrorSystemError(
			"gfs_pio_write", gfarm_error_to_errno(e));
		gfarm_handle->eof = GLOBUS_TRUE;
		goto finish;
	}
	uncache(gfarm_handle->path);
	gfarm_handle->offset = offset + rv;
skip:
	if (eof) {
		result = GLOBUS_SUCCESS;
		gfarm_handle->eof = GLOBUS_TRUE;
		goto finish;
	}
	/* continue */
	globus_mutex_unlock(&gfarm_handle->mutex);
	globus_gridftp_server_register_read(
		op, buffer, gfarm_handle->block_size,
		gfarm_import_cb, gfarm_handle);
	return;
finish:
	/* end of this thread */
	gfarm_handle->concurrency_count--;
	if (result != GLOBUS_SUCCESS) {
		gfarm_handle->save_result = result;
	}
	if (gfarm_handle->concurrency_count <= 0 && gfarm_handle->eof) {
		e = gfs_pio_close(gfarm_handle->gf);
		if (e != GFARM_ERR_NO_ERROR &&
		    gfarm_handle->save_result == GLOBUS_SUCCESS)
			gfarm_handle->save_result = gfarm_close_error(
			    "gfs_pio_close", e);

		if (gfarm_handle->mtime >= 0) {
			e = gfarm_utime(
				op, gfarm_handle->path, gfarm_handle->mtime);
			if (e != GFARM_ERR_NO_ERROR &&
				gfarm_handle->save_result == GLOBUS_SUCCESS) {
				gfarm_handle->save_result =
					GlobusGFSErrorSystemError(
						"gfarm_utime",
						gfarm_error_to_errno(e));
			}
		}

		uncache(gfarm_handle->path);
		globus_gridftp_server_finished_transfer(
			op, gfarm_handle->save_result);
		gfarm_handle->done = GLOBUS_TRUE;
	}
	globus_mutex_unlock(&gfarm_handle->mutex);
	return;
}

static void
globus_l_gfs_gfarm_recv(
	globus_gfs_operation_t op,
	globus_gfs_transfer_info_t *transfer_info, void *user_arg)
{
	globus_l_gfs_gfarm_handle_t *gfarm_handle;
	int i;
	mode_t um;
	globus_result_t result;
	gfarm_error_t e;
	GlobusGFSName(globus_l_gfs_gfarm_recv);

	gfarm_handle = (globus_l_gfs_gfarm_handle_t *) user_arg;
	gfarm_handle->done = GLOBUS_FALSE;
	gfarm_handle->eof = GLOBUS_FALSE;
	gfarm_handle->concurrency_count = 0;
	gfarm_handle->offset = 0;
	gfarm_handle->save_result = GLOBUS_SUCCESS;
	gfarm_handle->path = transfer_info->pathname;

	result = globus_gridftp_server_get_recv_modification_time(
		op, &gfarm_handle->mtime);
	if (result != GLOBUS_SUCCESS) {
		result = GlobusGFSErrorWrapFailed(
			"globus_gridftp_server_get_recv_modification_time",
			result);
		globus_gridftp_server_finished_transfer(op, result);
		return;
	}

	um = umask(0022);
	umask(um);
	e = gfs_pio_create(transfer_info->pathname,
			   GFARM_FILE_TRUNC | GFARM_FILE_WRONLY,
			   0666 & ~um,
			   &gfarm_handle->gf);
	if (e != GFARM_ERR_NO_ERROR) {
		result = GlobusGFSErrorSystemError("gfs_pio_create",
						   gfarm_error_to_errno(e));
		globus_gridftp_server_finished_transfer(op, result);
		return;
	}
	uncache_parent(transfer_info->pathname);
	globus_gridftp_server_begin_transfer(op, 0, gfarm_handle);

	globus_mutex_lock(&gfarm_handle->mutex);
	result = buffers_initialize(op, gfarm_handle);
	if (result != GLOBUS_SUCCESS)
		goto error;
	for (i = 0; i < gfarm_handle->concurrency; i++) {
		gfarm_handle->concurrency_count++;
		result = globus_gridftp_server_register_read(
			op, gfarm_handle->buffers[i],
			gfarm_handle->block_size,
			gfarm_import_cb, gfarm_handle);
		if (result != GLOBUS_SUCCESS)
			goto error;
	}
	globus_mutex_unlock(&gfarm_handle->mutex);
	return;
error:
	gfarm_handle->done = GLOBUS_TRUE;
	globus_mutex_unlock(&gfarm_handle->mutex);
	gfs_pio_close(gfarm_handle->gf);
	uncache(transfer_info->pathname);
	globus_gridftp_server_finished_transfer(op, result);
	return;
}

/*************************************************************************
 *  send
 *  ----
 *  This interface function is called when the client requests to receive
 *  a file from the server.
 *
 *  To send a file to the client the following functions will be used
 *  in roughly the presented order.  They are doced in more detail
 *  with the gridftp server documentation.
 *
 *      globus_gridftp_server_begin_transfer();
 *      globus_gridftp_server_register_write();
 *      globus_gridftp_server_finished_transfer();
 *
 ************************************************************************/
static void
gfarm_export_and_register_write(
	globus_gfs_operation_t op,
	globus_l_gfs_gfarm_handle_t *gfarm_handle, globus_byte_t *buf);

static void
gfarm_export_cb(
	globus_gfs_operation_t op,
	globus_result_t result,
	globus_byte_t *buffer,
	globus_size_t nbytes,
	void *user_arg)
{
	globus_l_gfs_gfarm_handle_t *gfarm_handle;
	GlobusGFSName(gfarm_export_cb);

	gfarm_handle = (globus_l_gfs_gfarm_handle_t *) user_arg;
	/* next */
	gfarm_export_and_register_write(op, gfarm_handle, buffer);
}

static void
gfarm_export_and_register_write(
	globus_gfs_operation_t op,
	globus_l_gfs_gfarm_handle_t *gfarm_handle, globus_byte_t *buf)
{
	int rv;
	globus_result_t result;
	gfarm_error_t e;
	GlobusGFSName(gfarm_read_and_register_write);

	globus_mutex_lock(&gfarm_handle->mutex);
	if (gfarm_handle->done)
		goto end;

	e = gfs_pio_read(gfarm_handle->gf, buf,
			 gfarm_handle->block_size, &rv);
	if (e != GFARM_ERR_NO_ERROR) {
		result = GlobusGFSErrorSystemError(
			"gfs_pio_read", gfarm_error_to_errno(e));
		goto finish;
	}
	if (rv == 0) { /* end */
		result =  GLOBUS_SUCCESS;
		goto finish;
	}
	/* regist and send */
	result = globus_gridftp_server_register_write(
		op, buf, rv, gfarm_handle->offset,
		-1, gfarm_export_cb, gfarm_handle);
	gfarm_handle->offset += rv;
	if (result == GLOBUS_SUCCESS)
		goto end; /* next */
finish:
	e = gfs_pio_close(gfarm_handle->gf);
	if (e != GFARM_ERR_NO_ERROR && result == GLOBUS_SUCCESS)
		result = GlobusGFSErrorSystemError("gfs_pio_close",
		    gfarm_error_to_errno(e));
	globus_gridftp_server_finished_transfer(op, result);
	gfarm_handle->done = GLOBUS_TRUE;
end:
	globus_mutex_unlock(&gfarm_handle->mutex);
	return;
}

static void
globus_l_gfs_gfarm_send(
	globus_gfs_operation_t op,
	globus_gfs_transfer_info_t *transfer_info,
	void *user_arg)
{
	globus_l_gfs_gfarm_handle_t *gfarm_handle;
	globus_result_t result;
	globus_off_t o;
	int i;
	gfarm_error_t e;
	GlobusGFSName(globus_l_gfs_gfarm_send);

	gfarm_handle = (globus_l_gfs_gfarm_handle_t *) user_arg;
	gfarm_handle->done = GLOBUS_FALSE;
	gfarm_handle->offset = 0;
	e = gfs_pio_open(transfer_info->pathname,
			 GFARM_FILE_RDONLY, &gfarm_handle->gf);
	if (e != GFARM_ERR_NO_ERROR) {
		result = GlobusGFSErrorSystemError("gfs_pio_open",
						   gfarm_error_to_errno(e));
		globus_gridftp_server_finished_transfer(op, result);
		return;
	}
	globus_gridftp_server_get_read_range(
		op, &gfarm_handle->offset, &gfarm_handle->read_len);
	globus_gridftp_server_begin_transfer(op, 0, gfarm_handle);

	e = gfs_pio_seek(gfarm_handle->gf, gfarm_handle->offset,
			 GFARM_SEEK_SET, &o);
	if (e != GFARM_ERR_NO_ERROR) {
		result = GlobusGFSErrorSystemError("gfs_pio_seek",
		    gfarm_error_to_errno(e));
		goto error;
	}
	result = buffers_initialize(op, gfarm_handle);
	if (result != GLOBUS_SUCCESS)
		goto error;
	for (i = 0; i < gfarm_handle->concurrency; i++) {
		gfarm_export_and_register_write(op, gfarm_handle,
						gfarm_handle->buffers[i]);
	}
	/* start */
	return;
error:
	globus_gridftp_server_finished_transfer(op, result);
	gfs_pio_close(gfarm_handle->gf);
	return;
}

static int globus_l_gfs_gfarm_activate(void);

static int globus_l_gfs_gfarm_deactivate(void);

/*
 *  no need to change this
 */
static globus_gfs_storage_iface_t globus_l_gfs_gfarm_dsi_iface = {
	GLOBUS_GFS_DSI_DESCRIPTOR_BLOCKING | GLOBUS_GFS_DSI_DESCRIPTOR_SENDER,
	globus_l_gfs_gfarm_start,
	globus_l_gfs_gfarm_destroy,
	NULL, /* list */
	globus_l_gfs_gfarm_send,
	globus_l_gfs_gfarm_recv,
	NULL, /* trev */
	NULL, /* active */
	NULL, /* passive */
	NULL, /* data destroy */
	globus_l_gfs_gfarm_command,
	globus_l_gfs_gfarm_stat,
	NULL,
	NULL
};

/*
 *  no need to change this
 */
GlobusExtensionDefineModule(globus_gridftp_server_gfarm) = {
	"globus_gridftp_server_gfarm",
	globus_l_gfs_gfarm_activate,
	globus_l_gfs_gfarm_deactivate,
	NULL,
	NULL,
	&local_version
};

/*
 *  no need to change this
 */
static int
globus_l_gfs_gfarm_activate(void)
{
	globus_extension_registry_add(
		GLOBUS_GFS_DSI_REGISTRY,
		"gfarm",
		GlobusExtensionMyModule(globus_gridftp_server_gfarm),
		&globus_l_gfs_gfarm_dsi_iface);
	return (0);
}

/*
 *  no need to change this
 */
static int
globus_l_gfs_gfarm_deactivate(void)
{
	globus_extension_registry_remove(
		GLOBUS_GFS_DSI_REGISTRY, "gfarm");
	return (0);
}
