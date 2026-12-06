/* ext/openssl's symmetric part on libcrypto's EVP: openssl_encrypt, openssl_decrypt (CBC, CTR, ECB, GCM, CCM, OCB ...),
 * the cipher lengths, openssl_digest, openssl_random_pseudo_bytes and openssl_error_string, with php's warnings for a
 * short key (zero padded), an IV of the wrong length (padded with \0 or truncated) and an unknown cipher. Included by
 * phprt_builtins_ext.inc. */
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

static PStr *ossl_b64(const unsigned char *p, int n) {
  unsigned char *o = xalloc((size_t)(4 * ((n + 2) / 3) + 1));
  int k = EVP_EncodeBlock(o, p, n);
  PStr *s = new_str((const char *)o, k);
  free(o);
  return s;
}

/* base64 as php_base64_decode reads it: other characters skipped, '=' ends the data. NULL when bits are left over. */
static PStr *ossl_unb64(PStr *s) {
  Buf b = {0};
  uint32_t acc = 0;
  int bits = 0;
  for (int64_t i = 0; i < s->len; i++) {
    char c = s->s[i];
    if (c == '=') break;
    int v = c >= 'A' && c <= 'Z'   ? c - 'A'
            : c >= 'a' && c <= 'z' ? c - 'a' + 26
            : c >= '0' && c <= '9' ? c - '0' + 52
            : c == '+'             ? 62
            : c == '/'             ? 63
                                   : -1;
    if (v < 0) continue;
    acc = (acc << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      char o = (char)((acc >> bits) & 0xff);
      buf_put(&b, &o, 1);
    }
  }
  if (bits >= 6) {
    free(b.p);
    return NULL;
  }
  return b.p ? buf_str(&b) : new_str("", 0);
}

static const EVP_CIPHER *ossl_cipher(const char *fn, PStr *name) {
  const EVP_CIPHER *c = EVP_get_cipherbyname(name->s);
  if (!c) warnf("%s(): Unknown cipher algorithm", fn);
  return c;
}

static int ossl_aead(const EVP_CIPHER *c) { return (EVP_CIPHER_flags(c) & EVP_CIPH_FLAG_AEAD_CIPHER) != 0; }

/* openssl_encrypt (ENC) or openssl_decrypt */
static int ossl_crypt(PV *r, PV *args, int nargs, int enc) {
  const char *fn = enc ? "openssl_encrypt" : "openssl_decrypt";
  PStr *data = to_str(deref(&args[0])), *name = to_str(deref(&args[1])), *pass = to_str(deref(&args[2]));
  int64_t opts = nargs > 3 ? get_long(deref(&args[3])) : 0;
  PStr *iv = nargs > 4 ? to_str(deref(&args[4])) : new_str("", 0);
  const PV *tagv = !enc && nargs > 5 ? deref(&args[5]) : NULL;
  PStr *aad = nargs > 6 ? to_str(deref(&args[6])) : new_str("", 0);
  int64_t tag_len = enc && nargs > 7 ? get_long(deref(&args[7])) : 16;
  const EVP_CIPHER *c = ossl_cipher(fn, name);
  if (!c) {
    set_bool(r, 0);
    return 1;
  }
  int aead = ossl_aead(c), mode = EVP_CIPHER_mode(c);
  int ccm = mode == EVP_CIPH_CCM_MODE;
  int ivl = EVP_CIPHER_iv_length(c);
  if (!enc && !(opts & 1)) {
    data = ossl_unb64(data);
    if (!data) {
      warnf("openssl_decrypt(): Failed to base64 decode the input");
      set_bool(r, 0);
      return 1;
    }
  }
  if (enc && iv->len == 0 && ivl > 0 && !aead)
    warnf("openssl_encrypt(): Using an empty Initialization Vector (iv) is potentially insecure and not recommended");
  /* the IV: an AEAD cipher takes its length, any other is padded or cut to its own */
  unsigned char *ivp = (unsigned char *)iv->s;
  int set_ivlen = 0;
  if (iv->len != ivl) {
    if (aead && iv->len > 0) {
      set_ivlen = 1;
      ivl = (int)iv->len;
    } else if (iv->len < ivl) {
      if (iv->len)
        warnf("%s(): IV passed is only %lld bytes long, cipher expects an IV of precisely %d bytes, padding with \\0",
              fn, (long long)iv->len, ivl);
      ivp = xalloc((size_t)ivl);
      memset(ivp, 0, (size_t)ivl);
      memcpy(ivp, iv->s, (size_t)iv->len);
    } else {
      warnf("%s(): IV passed is %lld bytes long which is longer than the %d expected by selected cipher, truncating", fn,
            (long long)iv->len, ivl);
    }
  }
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  int ok = EVP_CipherInit_ex(ctx, c, NULL, NULL, NULL, enc);
  if (ok && set_ivlen) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN, ivl, NULL);
  if (ok && aead && enc && ccm) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, (int)tag_len, NULL);
  if (ok && aead && !enc) {
    if (!tagv || tagv->tag != PHP_STRING) {
      warnf("openssl_decrypt(): A tag should be provided when using AEAD mode");
      EVP_CIPHER_CTX_free(ctx);
      set_bool(r, 0);
      return 1;
    }
    PStr *t = str(tagv);
    ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, (int)t->len, t->s);
  }
  /* the key: zero padded to the cipher's length, or that length set when the cipher's is variable */
  int kl = EVP_CIPHER_key_length(c);
  unsigned char *kp = (unsigned char *)pass->s;
  if (pass->len < kl && !(opts & 4)) {
    kp = xalloc((size_t)kl);
    memset(kp, 0, (size_t)kl);
    memcpy(kp, pass->s, (size_t)pass->len);
  } else if (pass->len > kl && (EVP_CIPHER_flags(c) & EVP_CIPH_VARIABLE_LENGTH)) {
    EVP_CIPHER_CTX_set_key_length(ctx, (int)pass->len);
  }
  if (ok) ok = EVP_CipherInit_ex(ctx, NULL, NULL, kp, ivp, enc);
  if (ok && (opts & 2)) EVP_CIPHER_CTX_set_padding(ctx, 0);
  int outl = 0, finl = 0;
  if (ok && ccm) ok = EVP_CipherUpdate(ctx, NULL, &outl, NULL, (int)data->len);
  if (ok && aead && aad->len) ok = EVP_CipherUpdate(ctx, NULL, &outl, (const unsigned char *)aad->s, (int)aad->len);
  unsigned char *out = xalloc((size_t)data->len + (size_t)EVP_CIPHER_block_size(c) + 1);
  outl = 0;
  if (ok) ok = EVP_CipherUpdate(ctx, out, &outl, (const unsigned char *)data->s, (int)data->len);
  if (ok && !(ccm && !enc)) ok = EVP_CipherFinal_ex(ctx, out + outl, &finl);
  if (ok) {
    outl += finl;
    if (enc && aead) {
      unsigned char tag[64];
      if (tag_len < 1 || tag_len > 16) tag_len = 16;
      if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, (int)tag_len, tag) == 1 && nargs > 5)
        set_pstr(W(&args[5]), new_str((const char *)tag, tag_len));
    }
    if (!enc || (opts & 1)) set_pstr(r, new_str((const char *)out, outl));
    else set_pstr(r, ossl_b64(out, outl));
  } else {
    set_bool(r, 0);
  }
  free(out);
  if (kp != (unsigned char *)pass->s) free(kp);
  if (ivp != (unsigned char *)iv->s) free(ivp);
  EVP_CIPHER_CTX_free(ctx);
  return 1;
}

static int openssl_builtin(int id, PV *r, PV *args, int nargs) {
  switch (id) {
    case B_OPENSSL_ENCRYPT: return ossl_crypt(r, args, nargs, 1);
    case B_OPENSSL_DECRYPT: return ossl_crypt(r, args, nargs, 0);
    case B_OPENSSL_CIPHER_IV_LENGTH:
    case B_OPENSSL_CIPHER_KEY_LENGTH: {
      PStr *name = to_str(deref(&args[0]));
      const char *fn = id == B_OPENSSL_CIPHER_IV_LENGTH ? "openssl_cipher_iv_length" : "openssl_cipher_key_length";
      if (name->len == 0) {
        char m[160];
        snprintf(m, sizeof m, "%s(): Argument #1 ($cipher_algo) cannot be empty", fn);
        phprt_throw_new("ValueError", m);
      }
      const EVP_CIPHER *c = ossl_cipher(fn, name);
      if (!c) set_bool(r, 0);
      else set_long(r, id == B_OPENSSL_CIPHER_IV_LENGTH ? EVP_CIPHER_iv_length(c) : EVP_CIPHER_key_length(c));
      return 1;
    }
    case B_OPENSSL_RANDOM_PSEUDO_BYTES: {
      int64_t n = get_long(deref(&args[0]));
      if (n <= 0) phprt_throw_new("ValueError", "openssl_random_pseudo_bytes(): Argument #1 ($length) must be greater than 0");
      unsigned char *b = xalloc((size_t)n);
      RAND_bytes(b, (int)n);
      set_pstr(r, new_str((const char *)b, n));
      free(b);
      if (nargs > 1) set_bool(W(&args[1]), 1);
      return 1;
    }
    case B_OPENSSL_ERROR_STRING: {
      unsigned long e = ERR_get_error();
      if (!e) {
        set_bool(r, 0);
        return 1;
      }
      char m[256];
      ERR_error_string_n(e, m, sizeof m);
      set_pstr(r, cstr(m));
      return 1;
    }
    case B_OPENSSL_GET_CIPHER_METHODS: {
      static const char *const names[] = {
          "aes-128-cbc", "aes-128-ccm", "aes-128-cfb", "aes-128-ctr", "aes-128-ecb", "aes-128-gcm", "aes-128-ocb",
          "aes-128-ofb", "aes-192-cbc", "aes-192-ccm", "aes-192-cfb", "aes-192-ctr", "aes-192-ecb", "aes-192-gcm",
          "aes-192-ocb", "aes-192-ofb", "aes-256-cbc", "aes-256-ccm", "aes-256-cfb", "aes-256-ctr", "aes-256-ecb",
          "aes-256-gcm", "aes-256-ocb", "aes-256-ofb", "chacha20", "chacha20-poly1305"};
      PArr *a = new_arr(32);
      for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (EVP_get_cipherbyname(names[i])) set_pstr(arr_append(a), cstr(names[i]));
      set_parr(r, a);
      return 1;
    }
    case B_OPENSSL_DIGEST: {
      PStr *data = to_str(deref(&args[0])), *name = to_str(deref(&args[1]));
      int raw = nargs > 2 && phprt_truthy(deref(&args[2]));
      const EVP_MD *md = EVP_get_digestbyname(name->s);
      if (!md) {
        warnf("openssl_digest(): Unknown digest algorithm");
        set_bool(r, 0);
        return 1;
      }
      unsigned char d[EVP_MAX_MD_SIZE];
      unsigned int dl = 0;
      EVP_Digest(data->s, (size_t)data->len, d, &dl, md, NULL);
      digest_result(r, d, (int)dl, raw);
      return 1;
    }
  }
  return 0;
}
