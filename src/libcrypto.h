// MIT: OpenSSL's libcrypto, loaded by soname when first needed, so one build of the bridge
// runs with whichever OpenSSL the system has: 4.x, 3.x or 1.1.1. Only functions present
// in all of them are used; OpenSSL's own headers (any of those versions) supply the types.
#pragma once

#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <openssl/pkcs7.h>
#include <openssl/x509.h>

namespace ffxvk {

#define FFXVK_CRYPTO_FUNCTIONS(X)                                                                  \
    X(OPENSSL_init_crypto) X(CRYPTO_free) X(CRYPTO_memcmp) X(OPENSSL_sk_num) X(OPENSSL_sk_value)   \
    X(OBJ_obj2txt) X(OBJ_obj2nid) X(OBJ_nid2sn) X(ASN1_STRING_get0_data)                          \
    X(d2i_ASN1_INTEGER) X(ASN1_INTEGER_free) X(ASN1_INTEGER_to_BN)                                \
    X(BN_free) X(BN_is_negative) X(BN_is_zero) X(BN_num_bits) X(BN_bn2bin)                         \
    X(EVP_get_digestbyname) X(EVP_MD_CTX_new) X(EVP_MD_CTX_free) X(EVP_DigestInit_ex)             \
    X(EVP_DigestUpdate) X(EVP_DigestFinal_ex)                                                      \
    X(BIO_f_md) X(BIO_new) X(BIO_new_mem_buf) X(BIO_ctrl) X(BIO_push) X(BIO_read) X(BIO_free)      \
    X(BIO_free_all)                                                                                \
    X(d2i_PKCS7) X(PKCS7_free) X(PKCS7_cert_from_signer_info) X(PKCS7_signatureVerify)            \
    X(d2i_X509_SIG) X(X509_SIG_free) X(X509_SIG_get0)                                              \
    X(X509_get_issuer_name) X(i2d_X509_NAME) X(X509_get0_serialNumber) X(X509_get_X509_PUBKEY)     \
    X(X509_PUBKEY_get0_param) X(i2d_X509) X(X509_get_version)

struct Crypto {
#define FFXVK_CRYPTO_MEMBER(name) decltype(&::name) name = nullptr;
    FFXVK_CRYPTO_FUNCTIONS(FFXVK_CRYPTO_MEMBER)
#undef FFXVK_CRYPTO_MEMBER
    // ASN1_STRING_get_length from OpenSSL 4.1 (ASN1_STRING_length is deprecated there), else ASN1_STRING_length
    int (*ASN1_STRING_length)(const ASN1_STRING*) = nullptr;

    // The macros of OpenSSL's headers that call functions, the same in all supported versions
    const EVP_MD* digestOf(const ASN1_OBJECT* o) const { return EVP_get_digestbyname(OBJ_nid2sn(OBJ_obj2nid(o))); }
    int numBytes(const BIGNUM* n) const { return (BN_num_bits(n) + 7) / 8; }
    void release(void* p) const { CRYPTO_free(p, __FILE__, __LINE__); }   // OPENSSL_free
};

// The loaded libcrypto, or nullptr when none is found (signatures then fail to verify).
// FFXVK_LIBCRYPTO (a soname or a path) is tried before libcrypto.so.4, .so.3 and .so.1.1.
const Crypto* crypto();

} // namespace ffxvk
