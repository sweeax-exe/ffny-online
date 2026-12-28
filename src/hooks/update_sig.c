/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The project's signature check: see update_sig.h. */
#define _CRT_SECURE_NO_WARNINGS
#include "update_sig.h"
#include <string.h>

const char update_public_key[] =
    "6f8ce805a386c294c1a24de83d07ce6a0c296ebf836d00434e9a5f0256c6dd7a"
    "6d60d26ef38562ee1e29b99dddca155d89f2a6a28a32c4559c78ea00d28e5c05";

int update_unhex(const char *text, unsigned char *out, unsigned long bytes)
{
    /* By hand: sscanf's "%2x" also takes a blank or a sign for a digit, and "0x" differently on each system. */
    unsigned long i;
    for (i = 0; i < 2 * bytes; i++) {
        char c = text[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) return 0;            /* the end of the text too */
        out[i / 2] = (unsigned char)(i & 1 ? out[i / 2] | v : v << 4);
    }
    return 1;
}

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")

int update_signature_ok(const char *data, unsigned long size, const char *sig_hex, const char *key_hex)
{
    struct { BCRYPT_ECCKEY_BLOB head; unsigned char xy[64]; } blob;
    unsigned char sig[64], digest[32];
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_KEY_HANDLE key = NULL;
    int ok = 0;
    if (!key_hex) key_hex = update_public_key;
    if (strlen(sig_hex) < 128 || strlen(key_hex) < 128 || !update_unhex(sig_hex, sig, 64) ||
        !update_unhex(key_hex, blob.xy, 64))
        return 0;
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, (PUCHAR)data, size, digest, 32) != 0) return 0;
    blob.head.dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    blob.head.cbKey = 32;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, NULL, 0) == 0 &&
        BCryptImportKeyPair(alg, NULL, BCRYPT_ECCPUBLIC_BLOB, &key, (PUCHAR)&blob, sizeof(blob), 0) == 0)
        ok = BCryptVerifySignature(key, NULL, digest, 32, sig, 64, 0) == 0;
    if (key) BCryptDestroyKey(key);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}
#elif DEFJAM_ONLINE_POSIX && defined(__APPLE__)
/* macOS: the same check through Apple's Security framework, so the game needs no library of its own for it. The framework
 * takes the signature in DER and may see r and s only as numbers, so what BCrypt and OpenSSL refuse by themselves
 * (r or s 0, or not below the group's order) is refused here before it (ecdsa_der.h). A point that is not on the curve
 * is refused by SecKeyCreateWithData. */
#include <CommonCrypto/CommonDigest.h>
#include <Security/Security.h>
#include "ecdsa_der.h"

int update_signature_ok(const char *data, unsigned long size, const char *sig_hex, const char *key_hex)
{
    unsigned char sig[64], point[65], digest[CC_SHA256_DIGEST_LENGTH], der[ECDSA_DER_MAX];
    CC_SHA256_CTX hash;
    CFMutableDictionaryRef attributes = NULL;
    CFNumberRef bits = NULL;
    CFDataRef key_data = NULL, digest_data = NULL, sig_data = NULL;
    SecKeyRef key = NULL;
    CFErrorRef error = NULL;
    int ok = 0, der_len, key_bits = 256;
    if (!key_hex) key_hex = update_public_key;
    if (strlen(sig_hex) < 128 || strlen(key_hex) < 128 || !update_unhex(sig_hex, sig, 64) ||
        !update_unhex(key_hex, point + 1, 64))
        return 0;
    if (!ecdsa_p256_in_range(sig) || !ecdsa_p256_in_range(sig + 32)) return 0;
    der_len = ecdsa_der(sig, der);
    point[0] = 0x04;        /* uncompressed */
    CC_SHA256_Init(&hash);
    while (size > 0) {      /* CC_LONG is 32 bits */
        CC_LONG piece = size > 0x40000000ul ? 0x40000000u : (CC_LONG)size;
        CC_SHA256_Update(&hash, data, piece);
        data += piece;
        size -= piece;
    }
    CC_SHA256_Final(digest, &hash);
    bits = CFNumberCreate(NULL, kCFNumberIntType, &key_bits);
    attributes = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    key_data = CFDataCreate(NULL, point, (CFIndex)sizeof(point));
    digest_data = CFDataCreate(NULL, digest, (CFIndex)sizeof(digest));
    sig_data = CFDataCreate(NULL, der, (CFIndex)der_len);
    if (bits && attributes && key_data && digest_data && sig_data) {
        CFDictionarySetValue(attributes, kSecAttrKeyType, kSecAttrKeyTypeECSECPrimeRandom);
        CFDictionarySetValue(attributes, kSecAttrKeyClass, kSecAttrKeyClassPublic);
        CFDictionarySetValue(attributes, kSecAttrKeySizeInBits, bits);
        key = SecKeyCreateWithData(key_data, attributes, &error);
        if (key)
            ok = SecKeyVerifySignature(key, kSecKeyAlgorithmECDSASignatureDigestX962SHA256, digest_data, sig_data,
                                       error ? NULL : &error) ? 1 : 0;
    }
    if (error) CFRelease(error);
    if (key) CFRelease(key);
    if (sig_data) CFRelease(sig_data);
    if (digest_data) CFRelease(digest_data);
    if (key_data) CFRelease(key_data);
    if (attributes) CFRelease(attributes);
    if (bits) CFRelease(bits);
    return ok;
}
#elif DEFJAM_ONLINE_POSIX
/* Linux: the same check through OpenSSL's libcrypto. The key is the raw P-256 point
 * (X then Y, 32 bytes each), the signature r then s (32 bytes each) over the SHA-256 of the data,
 * as BCrypt takes them on Windows. */
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/params.h>

int update_signature_ok(const char *data, unsigned long size, const char *sig_hex, const char *key_hex)
{
    unsigned char sig[64], point[65], digest[32], *der = NULL;
    unsigned int dlen = 0;
    int ok = 0, der_len;
    EVP_PKEY_CTX *kctx = NULL, *vctx = NULL;
    EVP_PKEY *key = NULL;
    ECDSA_SIG *es = NULL;
    BIGNUM *r = NULL, *s = NULL;
    OSSL_PARAM params[3];
    if (!key_hex) key_hex = update_public_key;
    if (strlen(sig_hex) < 128 || strlen(key_hex) < 128 || !update_unhex(sig_hex, sig, 64) ||
        !update_unhex(key_hex, point + 1, 64))
        return 0;
    point[0] = 0x04;        /* uncompressed */
    if (EVP_Digest(data, size, digest, &dlen, EVP_sha256(), NULL) != 1 || dlen != 32) return 0;
    params[0] = OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME, (char *)"prime256v1", 0);
    params[1] = OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PUB_KEY, point, sizeof(point));
    params[2] = OSSL_PARAM_construct_end();
    kctx = EVP_PKEY_CTX_new_from_name(NULL, "EC", NULL);
    if (!kctx || EVP_PKEY_fromdata_init(kctx) != 1 || EVP_PKEY_fromdata(kctx, &key, EVP_PKEY_PUBLIC_KEY, params) != 1)
        goto done;
    es = ECDSA_SIG_new();
    r = BN_bin2bn(sig, 32, NULL);
    s = BN_bin2bn(sig + 32, 32, NULL);
    if (!es || !r || !s || ECDSA_SIG_set0(es, r, s) != 1) goto done;
    r = s = NULL;           /* owned by es now */
    der_len = i2d_ECDSA_SIG(es, &der);
    if (der_len <= 0) goto done;
    vctx = EVP_PKEY_CTX_new(key, NULL);
    ok = vctx && EVP_PKEY_verify_init(vctx) == 1 &&
         EVP_PKEY_verify(vctx, der, (size_t)der_len, digest, sizeof(digest)) == 1;
done:
    OPENSSL_free(der);
    BN_free(r);
    BN_free(s);
    ECDSA_SIG_free(es);
    EVP_PKEY_CTX_free(vctx);
    EVP_PKEY_CTX_free(kctx);
    EVP_PKEY_free(key);
    return ok;
}
#else
int update_signature_ok(const char *data, unsigned long size, const char *sig_hex, const char *key_hex)
{
    (void)data; (void)size; (void)sig_hex; (void)key_hex;
    return 0;
}
#endif
