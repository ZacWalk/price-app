/* publication_win.c - the publication's reservation: fenced, as sys has no open that refuses a reparse point. Sharing
   nothing is the lock: no other open of the file succeeds while it is held. */

#include "publication.h"

#include <stdio.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static dd_status pa_reservation_failed(dd_error* err, DWORD code)
{
	char words[200];
	DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, words,
	                         (DWORD)sizeof words, NULL);
	while (n > 0 && (words[n - 1] == '\r' || words[n - 1] == '\n' || words[n - 1] == ' ' || words[n - 1] == '.'))
	{
		n -= 1;
	}
	words[n] = '\0';
	char text[256];
	snprintf(text, sizeof text, "destination reservation unavailable: %s", n > 0 ? words : "system error");
	return pa_fail(err, DD_IO, text);
}

dd_status pa_reservation_open(const char* path, pa_reservation* out, dd_error* err)
{
	out->native = 0;
	out->open = false;
	wchar_t wide[PA_PATH];
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, PA_PATH) == 0)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "destination reservation unavailable: invalid path");
	}
	const HANDLE h = CreateFileW(wide, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS,
	                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	if (h == INVALID_HANDLE_VALUE)
	{
		return pa_reservation_failed(err, GetLastError());
	}
	BY_HANDLE_FILE_INFORMATION info;
	if (!GetFileInformationByHandle(h, &info) ||
	    (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0)
	{
		CloseHandle(h);
		return pa_fail(err, DD_REFUSED, "publication files must be regular files, not links");
	}
	out->native = (intptr_t)h;
	out->open = true;
	return DD_OK;
}

void pa_reservation_close(pa_reservation* r)
{
	if (r->open)
	{
		CloseHandle((HANDLE)r->native);
	}
	r->native = 0;
	r->open = false;
}
