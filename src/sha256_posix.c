/* sha256_posix.c - SHA-256 through OpenSSL's libcrypto: fenced, as neither sys nor platform hashes. */

#include "binance.h"

#include <openssl/evp.h>

dd_status pa_sha256(dd_view_u8 data, uint8_t digest[32], dd_error* e)
{
	unsigned int length = 0; /* EVP_Digest's own type */
	if (digest == NULL || (data.p == NULL && data.len != 0))
	{
		return dd_fail(e, DD_INVALID_ARGUMENT, dd_string_cstr("Invalid SHA256 input"));
	}
	if (EVP_Digest(data.p, data.len, digest, &length, EVP_sha256(), NULL) != 1 || length != 32)
	{
		return dd_fail(e, DD_IO, dd_string_cstr("OpenSSL SHA256 operation failed"));
	}
	return DD_OK;
}
