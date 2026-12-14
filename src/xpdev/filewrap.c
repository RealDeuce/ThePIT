/* filewrap.c */

/* File-related system-call wrappers */

/* $Id: filewrap.c,v 1.33 2006/05/18 04:09:35 deuce Exp $ */

/****************************************************************************
 * @format.tab-size 4		(Plain Text/Source Code File Header)			*
 * @format.use-tabs true	(see http://www.synchro.net/ptsc_hdr.html)		*
 *																			*
 * Copyright 2004 Rob Swindell - http://www.synchro.net/copyright.html		*
 *																			*
 * This library is free software; you can redistribute it and/or			*
 * modify it under the terms of the GNU Lesser General Public License		*
 * as published by the Free Software Foundation; either version 2			*
 * of the License, or (at your option) any later version.					*
 * See the GNU Lesser General Public License for more details: lgpl.txt or	*
 * http://www.fsf.org/copyleft/lesser.html									*
 *																			*
 * Anonymous FTP access to the most recent released source is available at	*
 * ftp://vert.synchro.net, ftp://cvs.synchro.net and ftp://ftp.synchro.net	*
 *																			*
 * Anonymous CVS access to the development source and modification history	*
 * is available at cvs.synchro.net:/cvsroot/sbbs, example:					*
 * cvs -d :pserver:anonymous@cvs.synchro.net:/cvsroot/sbbs login			*
 *     (just hit return, no password is necessary)							*
 * cvs -d :pserver:anonymous@cvs.synchro.net:/cvsroot/sbbs checkout src		*
 *																			*
 * For Synchronet coding style and modification guidelines, see				*
 * http://www.synchro.net/source.html										*
 *																			*
 * You are encouraged to submit any modifications (preferably in Unix diff	*
 * format) via e-mail to mods@synchro.net									*
 *																			*
 * Note: If this box doesn't appear square, then you need to fix your tabs.	*
 ****************************************************************************/

/* OS-specific */
#if defined(__unix__)

#include <stdarg.h>		/* va_list */
#include <unistd.h>     /* ftruncate() */
#include <fcntl.h>      /* fcntl() file/record locking */
#include <errno.h>

#endif

/* ANSI */
#include <sys/types.h>	/* _dev_t */
#include <sys/stat.h>	/* struct stat */

#include "filewrap.h"	/* Verify prototypes */

/****************************************************************************/
/* Returns the modification time of the file in 'fd'						*/
/****************************************************************************/
time_t DLLCALL filetime(int fd)
{
	struct stat st;

	if(fstat(fd, &st)!=0)
		return(-1);

	return(st.st_mtime);
}

#if defined(__unix__) && !defined(__BORLANDC__)

/****************************************************************************/
/* Returns the length of the file in 'fd'									*/
/****************************************************************************/
long DLLCALL filelength(int fd)
{
	struct stat st;

	if(fstat(fd, &st)!=0)
		return(-1L);

	return(st.st_size);
}

static int set_file_lock(int fd, short type, long pos, long len)
{
	struct flock region = {0};

	region.l_type = type;
	region.l_whence = SEEK_SET;
	region.l_start = pos;
	region.l_len = len;
	return fcntl(fd, F_SETLK, &region);
}

/* Sets a lock on a portion of a file */
int DLLCALL lock(int fd, long pos, long len)
{
	int flags = fcntl(fd, F_GETFL);

	if (flags == -1)
		return -1;
	return set_file_lock(fd, (flags & O_ACCMODE) == O_RDONLY ? F_RDLCK : F_WRLCK,
	    pos, len);
}

/* Removes a lock from a portion of a file */
int DLLCALL unlock(int fd, long pos, long len)
{
	return set_file_lock(fd, F_UNLCK, pos, len);
}

/* Opens a file in specified sharing (file-locking) mode */
/*
 * This is how it *SHOULD* work:
 * Values of DOS 2-6.22 file sharing behavior: 
 *          | Second and subsequent Opens 
 * First    |Compat Deny   Deny   Deny   Deny 
 * Open     |       All    Write  Read   None 
 *          |R W RW R W RW R W RW R W RW R W RW
 * - - - - -| - - - - - - - - - - - - - - - - -
 * Compat R |Y Y Y  N N N  1 N N  N N N  1 N N
 *        W |Y Y Y  N N N  N N N  N N N  N N N
 *        RW|Y Y Y  N N N  N N N  N N N  N N N
 * - - - - -|
 * Deny   R |C C C  N N N  N N N  N N N  N N N
 * All    W |C C C  N N N  N N N  N N N  N N N
 *        RW|C C C  N N N  N N N  N N N  N N N
 * - - - - -|
 * Deny   R |2 C C  N N N  Y N N  N N N  Y N N
 * Write  W |C C C  N N N  N N N  Y N N  Y N N
 *        RW|C C C  N N N  N N N  N N N  Y N N
 * - - - - -| 
 * Deny   R |C C C  N N N  N Y N  N N N  N Y N
 * Read   W |C C C  N N N  N N N  N Y N  N Y N
 *        RW|C C C  N N N  N N N  N N N  N Y N
 * - - - - -| 
 * Deny   R |2 C C  N N N  Y Y Y  N N N  Y Y Y
 * None   W |C C C  N N N  N N N  Y Y Y  Y Y Y
 *        RW|C C C  N N N  N N N  N N N  Y Y Y
 * 
 * Legend:
 * Y = open succeeds, 
 * N = open fails with error code 05h. 
 * C = open fails, INT 24 generated. 
 * 1 = open succeeds if file read-only, else fails with error code. 
 * 2 = open succeeds if file read-only, else fails with INT 24 
 */
#if !defined(__QNX__)
int DLLCALL sopen(const char *fn, int sh_access, int share, ...)
{
	int pmode = S_IREAD;

	if (sh_access & O_CREAT) {
		va_list ap;
		va_start(ap, share);
		pmode = va_arg(ap, int);
		va_end(ap);
	}

	if (share == SH_DENYNO || share == SH_COMPAT)
		return open(fn, sh_access, pmode);

	/* Acquire the lock before truncating an existing file. */
	int fd = open(fn, sh_access & ~O_TRUNC, pmode);
	if (fd == -1)
		return -1;

	int access = sh_access & O_ACCMODE;
	/* POSIX requires a writable descriptor for a write lock. Read-only
	 * opens can exclude writers but cannot exclude other POSIX readers. */
	short type = access == O_RDONLY ? F_RDLCK : F_WRLCK;
	if (set_file_lock(fd, type, 0, 0) == -1
	    || ((sh_access & O_TRUNC) && ftruncate(fd, 0) == -1)) {
		int error = errno;
		close(fd);
		errno = error;
		return -1;
	}
	return fd;
}
#endif /* !QNX */

#elif defined(_MSC_VER) || defined(__MINGW32__) || defined(__DMC__)

#include <errno.h>

static int windows_range_lock(int file, long offset, long size, BOOL acquire)
{
	if (offset < 0 || size < 0) {
		errno = EINVAL;
		return -1;
	}
	HANDLE handle = (HANDLE)_get_osfhandle(file);
	if (handle == INVALID_HANDLE_VALUE) {
		errno = EBADF;
		return -1;
	}
	BOOL ok = acquire
	    ? LockFile(handle, (DWORD)offset, 0, (DWORD)size, 0)
	    : UnlockFile(handle, (DWORD)offset, 0, (DWORD)size, 0);
	if (ok)
		return 0;

	/* Wine's CRT can leave errno untouched on a lock conflict. */
	switch (GetLastError()) {
	case ERROR_LOCK_VIOLATION:
	case ERROR_SHARING_VIOLATION:
	case ERROR_ACCESS_DENIED:
		errno = EACCES;
		break;
	case ERROR_INVALID_HANDLE:
		errno = EBADF;
		break;
	case ERROR_NOT_LOCKED:
	case ERROR_INVALID_PARAMETER:
		errno = EINVAL;
		break;
	case ERROR_OPERATION_ABORTED:
		errno = EINTR;
		break;
	default:
		errno = EIO;
		break;
	}
	return -1;
}

int DLLCALL lock(int file, long offset, long size)
{
	return windows_range_lock(file, offset, size, TRUE);
}

int DLLCALL unlock(int file, long offset, long size)
{
	return windows_range_lock(file, offset, size, FALSE);
}

#endif	/* !Unix && (MSVC || MinGW) */

#ifdef __unix__
FILE *_fsopen(const char *pszFilename, const char *pszMode, int shmode)
{
	int file;
	int Mode=0;
	const char *p;
	
	for(p=pszMode;*p;p++)  {
		switch (*p)  {
			case 'r':
				Mode |= 1;
				break;
			case 'w':
				Mode |= 2;
				break;
			case 'a':
				Mode |= 4;
				break;
			case '+':
				Mode |= 8;
				break;
			case 'b':
			case 't':
				break;
			default:
				errno=EINVAL;
			return(NULL);
		}
	}
	switch(Mode)  {
		case 1:
			Mode=O_RDONLY;
			break;
		case 2:
			Mode=O_WRONLY|O_CREAT|O_TRUNC;
			break;
		case 4:
			Mode=O_APPEND|O_WRONLY|O_CREAT;
			break;
		case 9:
			Mode=O_RDWR;
			break;
		case 10:
			Mode=O_RDWR|O_CREAT|O_TRUNC;
			break;
		case 12:
			Mode=O_RDWR|O_APPEND|O_CREAT;
			break;
		default:
			errno=EINVAL;
			return(NULL);
	}
	if(Mode&O_CREAT)
		file=sopen(pszFilename,Mode,shmode,S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH);
	else
		file=sopen(pszFilename,Mode,shmode);
	if(file==-1)
		return(NULL);
	FILE *stream = fdopen(file, pszMode);
	if (!stream) {
		int error = errno;
		close(file);
		errno = error;
	}
	return stream;
}
#endif
