/*
 * OpenSSL's libcrypto (with its assembly): digests, MACs, key derivation,
 * block and stream ciphers with AEAD, RSA, ECDSA with deterministic nonces,
 * Ed25519 and X25519, big-number arithmetic and the random generator.
 *
 * The native run sets OPENSSL_ia32cap to the CPUID bits bridge32 offers
 * (SSE2, no AES-NI, no AVX), so both runs take the same code paths
 * (rc_native32.c). The keys below are test keys made for this file.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "rc.h"
#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>

static const char rsa_pem[] =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIIEvwIBADANBgkqhkiG9w0BAQEFAASCBKkwggSlAgEAAoIBAQC3N9tkFiycmuju\n"
    "i07vBvvkHUon66/4u0oeUDeqstkjWVWnvDU85xFlsYNCze7i1EnE7ZpAvVIz1zpT\n"
    "DKnMwLDLECdolVZCsh0DFKWmEaZ70XeqGPoH2g1HYHztLf0kmemilQFvQ4eKF55D\n"
    "K9AbLzD9t6Lu9pL4p8RReQYgtlFRFuLaa7WdSqcnzP/3o9JM0sKX4cJTITLOdM97\n"
    "DNTjrXQd1g1Po0r+Z98SWKGc8/s7a1ybaFt8XEYecvOwtHBv0N76IaSxVoE9G4KK\n"
    "Vwg9PxbcscJpxc6kU+5PmHy8Wzg8wPe4XEiazPssluJc+Fx8p9TM09xcQ4Z3q7u9\n"
    "xdH/GuxdAgMBAAECggEAArL+du+Csb3wf48q1welz1sFHChzO7laoq6w20FuRICM\n"
    "6/8wU5jd3z8pvWK2Sb4x5gZQFvMTEnNxxwZxO/R8xkkTI43Lqwjft4tm01cAOmPA\n"
    "HQ/oIxR5zJrlzEK4r4Da+cuzLTXz+btWWAv9sWDVGm/JpTaZvLMQB9k+F15IPWcP\n"
    "+S2HzT9GNb7HLgZ+A6w+/fDpWiTUyXXfcIggJjpsJEhFMoOXkYuD5HlhHCCjBr6a\n"
    "FXiF9pvkORwdkHsulexhYpSMfLhHbtL7ip3OtCeyhguIAhoC5F1vQv7tnjv6QzSO\n"
    "aLH8eR7MAoiNmIhfD5KpVZrof/5Bq9noXc13/q/FCwKBgQD3rLTrdcy0EeHGML0B\n"
    "R+1VDNBUIyRHv+pYze+Fhg0gvjz91GUBWEoNV9AZw5DrWVvkdbRGucAz1n3Q4slX\n"
    "h/asNf3u1PP5YYom9u3MgfXVlAUmRE6tVfImLR9/8BBJxUIpd3NpNmYjTxuE/hXf\n"
    "17bZvCPqhm6Yama4J1mewVHlowKBgQC9YH0gHvyzk938+ktt8Va8HCEhA8rS2d3h\n"
    "BpWjlr8eBkQ3+T6H7BfeuUShbyFDwDhY+SFW4SPfG3SgMYxsAGMypN6fHpnn8kKk\n"
    "/tX91F5rYMnDFnq2Fjd1B4KAqnYE0sEP8YaXPmn9j6T1aPgSVbxfnjY2zL+sqhVc\n"
    "wQXGOXkF/wKBgQCAHgG0b0pFt55PtDSA7iERxsAZVdhVmSvzZgvJyS8PSfko4G6j\n"
    "RHWB83O9cBGN/LpxMoXftAR9jC2nGTlHoxhxurgxjEzsKo2ZXFBkYrG1Go2TXvBH\n"
    "79aD8wGBX8A9OOHhq12zBiXNjAVTRVAxa1e1yAHYNlQNWbTq+8f7PEtN+wKBgQCr\n"
    "piuD09JkyqApTozUCC3/rtdwX0mVuBfegONdNaPhCPkIawf8l0hDflXwpRPXnwDz\n"
    "1EwdvU+QSAh7sq1+rxM6sil+vHPvwqwZdUptGfLDDSWTiGqNZLG7h6UIDnmOgaCw\n"
    "XNELgWz8gRiZwB0qMT/ewz6MiSUq0bcvLV2YgDtr7QKBgQCyao7eo73kHEuPb9ip\n"
    "cZph4EdBlCr2SJ49q4b21pJj/JjjaCrw6WTuFcGJeYzdfBlx9B4MqFpk6HB+27Em\n"
    "c+v7s3lWn3wwBvSmv/PgBzoXyy6zadhpcGCD/BYhYiJLc+dkTo43comAeK5xEGcB\n"
    "0F+hfvbYLrMccHw+0j0VP5BljA==\n"
    "-----END PRIVATE KEY-----\n";
static const char ec_pem[] =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgnuOVEl+lBqUJlT07\n"
    "udRdJXb2Fclra2X/Ve41VH0EYuGhRANCAAQtCCpXaAx2qsEBNa/agnsw8t1gaCWM\n"
    "PrjGiOa0y5KrMUr4k2VDVS0xg49azhWABEmqhjBMKvHFvrbwb9ZHd4aI\n"
    "-----END PRIVATE KEY-----\n";

static void hex(rc_out *o, const unsigned char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) rc_printf(o, "%02x", p[i]);
}

static unsigned char *pattern(size_t n, unsigned seed)
{
    unsigned char *b = (unsigned char *)malloc(n ? n : 1);
    size_t i;
    for (i = 0; i < n; i++) b[i] = (unsigned char)(i % 7 == 0 ? rc_rand(&seed) : 'a' + i % 26);
    return b;
}

static EVP_PKEY *load_key(const char *pem)
{
    BIO *b = BIO_new_mem_buf(pem, -1);
    EVP_PKEY *k = PEM_read_bio_PrivateKey(b, NULL, NULL, NULL);
    BIO_free(b);
    return k;
}

static void digests(rc_out *o)
{
    static const char *const names[] = { "MD5", "SHA1", "SHA256", "SHA512", "SHA3-256", "BLAKE2b512", "SHA512-256", "SM3" };
    static const size_t lens[] = { 0, 3, 64, 1000, 100003 };
    size_t i, j;
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        EVP_MD *md = EVP_MD_fetch(NULL, names[i], NULL);
        rc_printf(o, "%s:", names[i]);
        if (!md) { rc_printf(o, " unavailable\n"); ERR_clear_error(); continue; }
        for (j = 0; j < sizeof lens / sizeof lens[0]; j++) {
            unsigned char *buf = pattern(lens[j], (unsigned)j), d[64];
            unsigned dl = 0;
            EVP_Digest(buf, lens[j], d, &dl, md, NULL);
            rc_printf(o, " ");
            hex(o, d, dl < 12 ? dl : 12);
            free(buf);
        }
        rc_printf(o, "\n");
        EVP_MD_free(md);
    }
}

static void macs_kdfs(rc_out *o)
{
    unsigned char key[32], out[64], *msg = pattern(777, 3);
    unsigned ol = 0;
    size_t i;
    EVP_KDF *kdf;
    for (i = 0; i < sizeof key; i++) key[i] = (unsigned char)(i * 9 + 1);
    HMAC(EVP_sha256(), key, sizeof key, msg, 777, out, &ol);
    rc_printf(o, "HMAC-SHA256 "); hex(o, out, ol); rc_printf(o, "\n");
    PKCS5_PBKDF2_HMAC("password", 8, (const unsigned char *)"saltsalt", 8, 2000, EVP_sha256(), 32, out);
    rc_printf(o, "PBKDF2 "); hex(o, out, 32); rc_printf(o, "\n");
    kdf = EVP_KDF_fetch(NULL, "HKDF", NULL);
    if (kdf) {
        EVP_KDF_CTX *kc = EVP_KDF_CTX_new(kdf);
        OSSL_PARAM p[5];
        p[0] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, (char *)"SHA384", 0);
        p[1] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, key, sizeof key);
        p[2] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void *)"salt", 4);
        p[3] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, (void *)"info", 4);
        p[4] = OSSL_PARAM_construct_end();
        rc_printf(o, "HKDF %d ", EVP_KDF_derive(kc, out, 42, p));
        hex(o, out, 42);
        rc_printf(o, "\n");
        EVP_KDF_CTX_free(kc);
        EVP_KDF_free(kdf);
    }
    {
        EVP_MAC *mac = EVP_MAC_fetch(NULL, "CMAC", NULL);
        EVP_MAC_CTX *mc = EVP_MAC_CTX_new(mac);
        OSSL_PARAM p[2];
        size_t ml = 0;
        p[0] = OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_CIPHER, (char *)"AES-128-CBC", 0);
        p[1] = OSSL_PARAM_construct_end();
        EVP_MAC_init(mc, key, 16, p);
        EVP_MAC_update(mc, msg, 777);
        EVP_MAC_final(mc, out, &ml, sizeof out);
        rc_printf(o, "CMAC-AES "); hex(o, out, ml); rc_printf(o, "\n");
        EVP_MAC_CTX_free(mc);
        EVP_MAC_free(mac);
    }
    free(msg);
}

/* starts an encryption or decryption; CCM wants its nonce and tag
 * lengths, the expected tag (decrypting) and the message length first */
static void start(EVP_CIPHER_CTX *x, const EVP_CIPHER *c, int enc, const unsigned char *key, const unsigned char *iv,
                  unsigned char *tag, size_t len)
{
    int n = 0;
    if (EVP_CIPHER_get_mode(c) == EVP_CIPH_CCM_MODE) {
        EVP_CipherInit_ex2(x, c, NULL, NULL, enc, NULL);
        EVP_CIPHER_CTX_ctrl(x, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL);
        EVP_CIPHER_CTX_ctrl(x, EVP_CTRL_AEAD_SET_TAG, 16, enc ? NULL : tag);
        EVP_CipherInit_ex2(x, NULL, key, iv, enc, NULL);
        EVP_CipherUpdate(x, NULL, &n, NULL, (int)len);
    } else
        EVP_CipherInit_ex2(x, c, key, iv, enc, NULL);
    if (EVP_CIPHER_get_flags(c) & EVP_CIPH_FLAG_AEAD_CIPHER) EVP_CipherUpdate(x, NULL, &n, (const unsigned char *)"header", 6);
}

/* encrypts, decrypts, and with an AEAD checks a damaged tag is refused */
static void cipher(rc_out *o, const char *name, size_t len)
{
    EVP_CIPHER *c = EVP_CIPHER_fetch(NULL, name, NULL);
    EVP_CIPHER_CTX *x = EVP_CIPHER_CTX_new();
    unsigned char key[32], iv[16], tag[16], *pt = pattern(len, 11), *ct = (unsigned char *)malloc(len + 32), *back = (unsigned char *)malloc(len + 32);
    int n = 0, f = 0, tot, aead, ccm, ok;
    size_t i;
    rc_printf(o, "%s:", name);
    if (!c) { rc_printf(o, " unavailable\n"); ERR_clear_error(); goto done; }
    aead = (EVP_CIPHER_get_flags(c) & EVP_CIPH_FLAG_AEAD_CIPHER) != 0;
    ccm = EVP_CIPHER_get_mode(c) == EVP_CIPH_CCM_MODE;
    for (i = 0; i < sizeof key; i++) key[i] = (unsigned char)(0xA0 + i);
    for (i = 0; i < sizeof iv; i++) iv[i] = (unsigned char)(i * 3);
    memset(tag, 0, sizeof tag);
    start(x, c, 1, key, iv, NULL, len);
    EVP_EncryptUpdate(x, ct, &n, pt, (int)len);
    EVP_EncryptFinal_ex(x, ct + n, &f);
    tot = n + f;
    rc_printf(o, " %d bytes " RC_HASH_FMT, tot, RC_HASH_ARG(rc_hash(ct, (size_t)tot)));
    if (aead) {
        EVP_CIPHER_CTX_ctrl(x, EVP_CTRL_AEAD_GET_TAG, 16, tag);
        rc_printf(o, " tag ");
        hex(o, tag, 16);
    }
    /* CCM checks the tag in its update; the others in their final */
    start(x, c, 0, key, iv, tag, (size_t)tot);
    ok = EVP_DecryptUpdate(x, back, &n, ct, tot);
    if (aead && !ccm) EVP_CIPHER_CTX_ctrl(x, EVP_CTRL_AEAD_SET_TAG, 16, tag);
    f = 0;
    if (!ccm) ok = EVP_DecryptFinal_ex(x, back + n, &f);
    rc_printf(o, " back %s", ok && (size_t)(n + f) == len && !memcmp(back, pt, len) ? "ok" : "FAILED");
    if (aead) {
        tag[3] ^= 1;
        start(x, c, 0, key, iv, tag, len);
        ok = EVP_DecryptUpdate(x, back, &n, ct, (int)len);
        if (!ccm) {
            EVP_CIPHER_CTX_ctrl(x, EVP_CTRL_AEAD_SET_TAG, 16, tag);
            ok = EVP_DecryptFinal_ex(x, back + n, &f);
        }
        rc_printf(o, ", bad tag %s", ok > 0 ? "ACCEPTED" : "refused");
    }
    rc_printf(o, "\n");
    ERR_clear_error();
    EVP_CIPHER_free(c);
done:
    EVP_CIPHER_CTX_free(x);
    free(pt); free(ct); free(back);
}

static void sign(rc_out *o, const char *what, EVP_PKEY *k, const char *md, int pad, int nonce_type, int show)
{
    EVP_MD_CTX *m = EVP_MD_CTX_new();
    EVP_PKEY_CTX *pc = NULL;
    unsigned char sig[1024], *msg = pattern(1234, 21);
    size_t sl = sizeof sig;
    int ok;
    EVP_DigestSignInit_ex(m, &pc, md, NULL, NULL, k, NULL);
    if (pad) EVP_PKEY_CTX_set_rsa_padding(pc, pad);
    if (nonce_type) {
        OSSL_PARAM p[2];
        unsigned int nt = 1;
        p[0] = OSSL_PARAM_construct_uint(OSSL_SIGNATURE_PARAM_NONCE_TYPE, &nt);
        p[1] = OSSL_PARAM_construct_end();
        EVP_PKEY_CTX_set_params(pc, p);
    }
    ok = EVP_DigestSign(m, sig, &sl, msg, 1234);
    rc_printf(o, "%s: sign %d", what, ok);
    /* a random nonce makes even the length of a DER signature vary */
    if (show) rc_printf(o, ", %u bytes", (unsigned)sl);
    if (show) { rc_printf(o, " "); hex(o, sig, sl < 24 ? sl : 24); rc_printf(o, " " RC_HASH_FMT, RC_HASH_ARG(rc_hash(sig, sl))); }
    EVP_MD_CTX_reset(m);
    pc = NULL;
    EVP_DigestVerifyInit_ex(m, &pc, md, NULL, NULL, k, NULL);
    if (pad) EVP_PKEY_CTX_set_rsa_padding(pc, pad);
    rc_printf(o, ", verify %d", EVP_DigestVerify(m, sig, sl, msg, 1234));
    msg[5] ^= 1;
    EVP_MD_CTX_reset(m);
    pc = NULL;
    EVP_DigestVerifyInit_ex(m, &pc, md, NULL, NULL, k, NULL);
    if (pad) EVP_PKEY_CTX_set_rsa_padding(pc, pad);
    rc_printf(o, ", changed message %d\n", EVP_DigestVerify(m, sig, sl, msg, 1234));
    ERR_clear_error();
    EVP_MD_CTX_free(m);
    free(msg);
}

static void public_key(rc_out *o)
{
    EVP_PKEY *rsa = load_key(rsa_pem), *ec = load_key(ec_pem), *ed, *xa, *xb;
    unsigned char raw[32], ka[32], kb[32];
    size_t i, la = 32, lb = 32;
    if (!rsa || !ec) { rc_printf(o, "cannot read the keys\n"); return; }
    rc_printf(o, "RSA %d bits, EC %d bits\n", EVP_PKEY_get_bits(rsa), EVP_PKEY_get_bits(ec));
    sign(o, "RSA PKCS#1 SHA-256", rsa, "SHA256", RSA_PKCS1_PADDING, 0, 1);
    sign(o, "RSA PSS SHA-384", rsa, "SHA384", RSA_PKCS1_PSS_PADDING, 0, 0);
    sign(o, "ECDSA P-256 deterministic", ec, "SHA256", 0, 1, 1);
    sign(o, "ECDSA P-256 random", ec, "SHA256", 0, 0, 0);
    for (i = 0; i < 32; i++) raw[i] = (unsigned char)(i * 7 + 3);
    ed = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, raw, 32);
    sign(o, "Ed25519", ed, NULL, 0, 0, 1);
    xa = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, raw, 32);
    raw[0] ^= 0x55;
    xb = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, raw, 32);
    {
        EVP_PKEY_CTX *c = EVP_PKEY_CTX_new(xa, NULL);
        EVP_PKEY_derive_init(c);
        EVP_PKEY_derive_set_peer(c, xb);
        EVP_PKEY_derive(c, ka, &la);
        EVP_PKEY_CTX_free(c);
        c = EVP_PKEY_CTX_new(xb, NULL);
        EVP_PKEY_derive_init(c);
        EVP_PKEY_derive_set_peer(c, xa);
        EVP_PKEY_derive(c, kb, &lb);
        EVP_PKEY_CTX_free(c);
        rc_printf(o, "X25519 %s ", la == 32 && lb == 32 && !memcmp(ka, kb, 32) ? "agree" : "DIFFER");
        hex(o, ka, 32);
        rc_printf(o, "\n");
    }
    {
        /* RSA-OAEP: random padding, so only the round trip shows */
        EVP_PKEY_CTX *c = EVP_PKEY_CTX_new(rsa, NULL);
        unsigned char ct[256], back[256];
        size_t cl = sizeof ct, bl = sizeof back;
        EVP_PKEY_encrypt_init(c);
        EVP_PKEY_CTX_set_rsa_padding(c, RSA_PKCS1_OAEP_PADDING);
        EVP_PKEY_encrypt(c, ct, &cl, (const unsigned char *)"a secret message", 16);
        EVP_PKEY_decrypt_init(c);
        EVP_PKEY_CTX_set_rsa_padding(c, RSA_PKCS1_OAEP_PADDING);
        EVP_PKEY_decrypt(c, back, &bl, ct, cl);
        rc_printf(o, "RSA OAEP round trip %s\n", bl == 16 && !memcmp(back, "a secret message", 16) ? "ok" : "FAILED");
        ct[10] ^= 1;
        bl = sizeof back;
        EVP_PKEY_decrypt_init(c);
        EVP_PKEY_CTX_set_rsa_padding(c, RSA_PKCS1_OAEP_PADDING);
        rc_printf(o, "RSA OAEP damaged %s\n", EVP_PKEY_decrypt(c, back, &bl, ct, cl) > 0 ? "ACCEPTED" : "refused");
        ERR_clear_error();
        EVP_PKEY_CTX_free(c);
    }
    {
        /* a fresh key: random, so only whether it works */
        EVP_PKEY *k = EVP_PKEY_Q_keygen(NULL, NULL, "RSA", (size_t)1024);
        rc_printf(o, "RSA-1024 keygen %s\n", k && EVP_PKEY_get_bits(k) == 1024 ? "ok" : "FAILED");
        if (k) sign(o, "  with it", k, "SHA256", RSA_PKCS1_PADDING, 0, 0);
        EVP_PKEY_free(k);
        k = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-384");
        rc_printf(o, "P-384 keygen %s\n", k ? "ok" : "FAILED");
        if (k) sign(o, "  with it", k, "SHA384", 0, 0, 0);
        EVP_PKEY_free(k);
    }
    EVP_PKEY_free(rsa); EVP_PKEY_free(ec); EVP_PKEY_free(ed); EVP_PKEY_free(xa); EVP_PKEY_free(xb);
}

static void bignum(rc_out *o)
{
    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *a = BN_new(), *b = BN_new(), *m = BN_new(), *r = BN_new(), *f = BN_new();
    char *s;
    int i;
    BN_one(f);
    for (i = 2; i <= 60; i++) BN_mul_word(f, (BN_ULONG)i);
    s = BN_bn2dec(f);
    rc_printf(o, "60! = %s\n", s);
    OPENSSL_free(s);
    BN_hex2bn(&a, "123456789ABCDEF0FEDCBA987654321123456789ABCDEF0FEDCBA9876543211");
    BN_hex2bn(&b, "10001");
    BN_hex2bn(&m, "F123456789ABCDEF0FEDCBA987654321123456789ABCDEF0FEDCBA987654321123456789ABCDEF0FEDCBA987654321F");
    BN_mod_exp(r, a, b, m, ctx);
    s = BN_bn2hex(r);
    rc_printf(o, "modexp %s\n", s);
    OPENSSL_free(s);
    BN_mod_inverse(r, b, m, ctx);
    s = BN_bn2hex(r);
    rc_printf(o, "modinv %s\n", s);
    OPENSSL_free(s);
    BN_gcd(r, f, m, ctx);
    s = BN_bn2dec(r);
    rc_printf(o, "gcd %s\n", s);
    OPENSSL_free(s);
    BN_set_word(a, 1);
    BN_lshift(a, a, 127);
    BN_sub_word(a, 1);   /* 2^127 - 1, a Mersenne prime */
    rc_printf(o, "2^127-1 prime %d, 2^127-3 prime ", BN_check_prime(a, ctx, NULL));
    BN_sub_word(a, 2);
    rc_printf(o, "%d\n", BN_check_prime(a, ctx, NULL));
    BN_free(a); BN_free(b); BN_free(m); BN_free(r); BN_free(f);
    BN_CTX_free(ctx);
}

int RC_CALL rc_test(char *out, int cap)
{
    unsigned char rnd[64];
    RC_BEGIN(out, cap);
    rc_printf(o, "%s\n", OpenSSL_version(OPENSSL_VERSION));
    digests(o);
    macs_kdfs(o);
    cipher(o, "AES-128-CBC", 1000);
    cipher(o, "AES-256-CBC", 4096);
    cipher(o, "AES-128-CTR", 1001);
    cipher(o, "AES-256-GCM", 3333);
    cipher(o, "AES-128-CCM", 515);
    cipher(o, "AES-192-OFB", 777);
    cipher(o, "CHACHA20-POLY1305", 2049);
    cipher(o, "DES-EDE3-CBC", 512);
    cipher(o, "CAMELLIA-256-CBC", 512);
    cipher(o, "ARIA-128-GCM", 300);
    public_key(o);
    bignum(o);
    rc_printf(o, "RAND_bytes %d, priv %d\n", RAND_bytes(rnd, sizeof rnd), RAND_priv_bytes(rnd, sizeof rnd));
    {
        unsigned long e;
        ERR_raise_data(ERR_LIB_EVP, EVP_R_BAD_DECRYPT, "test %d", 42);
        e = ERR_peek_last_error();
        rc_printf(o, "error queue: lib %d reason %d %s\n", ERR_GET_LIB(e), ERR_GET_REASON(e), ERR_reason_error_string(e));
        ERR_clear_error();
    }
    RC_END();
}

int RC_CALL rc_bench_count(void) { return 3; }
const char *RC_CALL rc_bench_name(int i)
{
    static const char *const n[] = { "OpenSSL SHA-256 (16 MB)", "OpenSSL AES-128-GCM (16 MB)", "OpenSSL RSA-2048 sign (x40)" };
    return n[i];
}

static unsigned char *bench_buf;

unsigned RC_CALL rc_bench(int i, int quick)
{
    size_t n = quick ? (1u << 20) : (16u << 20);
    unsigned char d[64];
    if (!bench_buf) bench_buf = pattern(16u << 20, 1);
    if (i == 0) {
        unsigned dl = 0;
        EVP_Digest(bench_buf, n, d, &dl, EVP_sha256(), NULL);
        return (unsigned)rc_hash(d, dl);
    }
    if (i == 1) {
        static unsigned char key[16], iv[12];
        EVP_CIPHER_CTX *x = EVP_CIPHER_CTX_new();
        unsigned char *ct = (unsigned char *)malloc(n + 16);
        int l = 0;
        unsigned r;
        EVP_EncryptInit_ex2(x, EVP_aes_128_gcm(), key, iv, NULL);
        EVP_EncryptUpdate(x, ct, &l, bench_buf, (int)n);
        EVP_EncryptFinal_ex(x, ct + l, &l);
        EVP_CIPHER_CTX_ctrl(x, EVP_CTRL_AEAD_GET_TAG, 16, d);
        EVP_CIPHER_CTX_free(x);
        r = (unsigned)rc_hash(d, 16);
        free(ct);
        return r;
    }
    {
        EVP_PKEY *k = load_key(rsa_pem);
        EVP_MD_CTX *m = EVP_MD_CTX_new();
        unsigned char sig[256];
        size_t sl;
        int j;
        rc_u64 h = 0xcbf29ce484222325ull;
        for (j = 0; j < (quick ? 4 : 40); j++) {
            sl = sizeof sig;
            EVP_DigestSignInit_ex(m, NULL, "SHA256", NULL, NULL, k, NULL);
            EVP_DigestSign(m, sig, &sl, bench_buf + j, 100);
            h = rc_hash_more(h, sig, sl);
        }
        EVP_MD_CTX_free(m);
        EVP_PKEY_free(k);
        return (unsigned)h;
    }
}
