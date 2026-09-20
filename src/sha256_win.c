/* sha256_win.c - SHA-256 through BCrypt: fenced, as neither sys nor platform hashes. */

#include "binance.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <bcrypt.h>

dd_status pa_sha256(dd_view_u8 data, uint8_t digest[32], dd_error* e)
{
	BCRYPT_HASH_HANDLE hash = NULL;
	const uint8_t* next = data.p;
	size_t left = data.len;
	bool ok;
	if (digest == NULL || (data.p == NULL && data.len != 0))
	{
		return dd_fail(e, DD_INVALID_ARGUMENT, dd_string_cstr("Invalid SHA256 input"));
	}
	ok = BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, NULL, 0, NULL, 0, 0));
	/* BCrypt hashes at most 4 GiB a call. */
	while (ok && left != 0)
	{
		ULONG part = left > 0x40000000u ? 0x40000000u : (ULONG)left;
		ok = BCRYPT_SUCCESS(BCryptHashData(hash, (PUCHAR)(uintptr_t)next, part, 0));
		next += part;
		left -= part;
	}
	if (ok)
	{
		ok = BCRYPT_SUCCESS(BCryptFinishHash(hash, digest, 32, 0));
	}
	if (hash != NULL)
	{
		(void)BCryptDestroyHash(hash);
	}
	if (!ok)
	{
		return dd_fail(e, DD_IO, dd_string_cstr("BCrypt SHA256 operation failed"));
	}
	return DD_OK;
}
