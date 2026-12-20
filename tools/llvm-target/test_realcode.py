"""Real library code (foundation/lib) built by the SRC32 compiler and checked
against known answers made on the host (Python hashlib / hmac / cryptography)."""
import hashlib, hmac, os, unittest
from pathlib import Path

import test_cc
ROOT = test_cc.ROOT

try:
    from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
    from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
    from cryptography.hazmat.primitives.kdf.hkdf import HKDF
    from cryptography.hazmat.primitives import hashes
except ImportError:
    ChaCha20Poly1305 = None

LIB = ROOT / "foundation" / "lib"
INC = ["-I", str(ROOT / "foundation" / "include")]


def arr(name, data):
    return f"static const unsigned char {name}[{max(len(data), 1)}] = {{" + ",".join(str(b) for b in data) + "};\n"


def pattern(n, seed):
    x = seed
    out = bytearray()
    for _ in range(n):
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        out.append((x >> 16) & 0xFF)
    return bytes(out)


@unittest.skipIf(ChaCha20Poly1305 is None, "the cryptography package is required")
class Crypt(test_cc.Compiler):
    def test_crypt(self):
        key = pattern(32, 1)
        nonce = pattern(12, 2)
        ad = pattern(21, 3)
        msgs = [pattern(n, 10 + n) for n in (0, 1, 15, 16, 17, 63, 64, 65, 200, 1000)]
        src = '#include <foundation/crypt.h>\nvolatile unsigned status = 0xDEADBEEF;\n'
        src += arr("key", key) + arr("nonce", nonce) + arr("ad", ad)
        n = len(msgs)
        for i, m in enumerate(msgs):
            aead = ChaCha20Poly1305(key).encrypt(nonce, m, ad)
            src += arr(f"m{i}", m) + arr(f"sha{i}", hashlib.sha256(m).digest())
            src += arr(f"hm{i}", hmac.new(key, m, hashlib.sha256).digest()) + arr(f"ae{i}", aead)
        src += "typedef struct { const unsigned char *m; unsigned n; const unsigned char *sha, *hm, *ae; } V;\n"
        src += "static const V vs[] = {" + ",".join(
            f"{{m{i},{len(m)},sha{i},hm{i},ae{i}}}" for i, m in enumerate(msgs)) + "};\n"
        hk = HKDF(hashes.SHA256(), 96, ad, b"").derive(pattern(40, 4))
        src += arr("ikm", pattern(40, 4)) + arr("hkdf", hk)
        sk = pattern(32, 5)
        pk = X25519PrivateKey.from_private_bytes(sk)
        peer = X25519PrivateKey.from_private_bytes(pattern(32, 6)).public_key()
        shared = pk.exchange(peer)
        from cryptography.hazmat.primitives import serialization as S
        raw = lambda k: k.public_bytes(S.Encoding.Raw, S.PublicFormat.Raw)
        src += arr("sk", sk) + arr("pub", raw(pk.public_key())) + arr("peer", raw(peer)) + arr("shared", shared)
        src += r"""
static int eq(const unsigned char *a, const unsigned char *b, unsigned n) {
  for (unsigned i = 0; i < n; i++) if (a[i] != b[i]) return 0;
  return 1;
}
int main(void) {
  unsigned char buf[1100], out[32], big[96];
  unsigned sz;
  unsigned step = 0;
#define CHECK(c) do { step++; if (!(c)) { status = step; return 1; } } while (0)
  for (unsigned i = 0; i < sizeof(vs) / sizeof(vs[0]); i++) {
    const V *v = &vs[i];
    sz = 32; CHECK(cpt_sha256(out, &sz, v->m, v->n) == 0 && eq(out, v->sha, 32));
    sz = 32; CHECK(cpt_hmac_sha256(out, &sz, key, 32, v->m, v->n) == 0 && eq(out, v->hm, 32));
    sz = v->n + 16; CHECK(cpt_chacha20poly1305_seal(buf, &sz, v->m, v->n, ad, 21, key, nonce) == 0);
    CHECK(sz == v->n + 16 && eq(buf, v->ae, sz));
    unsigned c = sz; sz = v->n;
    CHECK(cpt_chacha20poly1305_open(buf, &sz, v->ae, c, ad, 21, key, nonce) == 0 && sz == v->n && eq(buf, v->m, v->n));
  }
  sz = 96; CHECK(cpt_hkdf_sha256(big, &sz, ad, 21, ikm, 40, 0, 0) == 0 && eq(big, hkdf, 96));
  CHECK(cpt_x25519_base(out, sk) == 0 && eq(out, pub, 32));
  CHECK(cpt_x25519(out, sk, peer) == 0 && eq(out, shared, 32));
  status = 0;
  return 0;
}
"""
        for opt in ("-O0", "-O1", "-O2", "-O3", "-Os"):
            with self.subTest(opt=opt):
                self.check(src, opt=opt, extra_sources=[LIB / "crypt" / "crypt.c"], cflags=INC, frames=int(os.environ.get("FRAMES", "600")))


class Compress(test_cc.Compiler):
    def test_rle_and_lzma(self):
        import lzma
        text = (b"the quick brown fox jumps over the lazy dog. " * 20) + pattern(300, 7) + bytes(200) + b"A" * 300
        packed = lzma.compress(text, format=lzma.FORMAT_ALONE,
                               filters=[{"id": lzma.FILTER_LZMA1, "dict_size": 1 << 16, "lc": 3, "lp": 0, "pb": 2}])
        src = "#include <foundation/lzma.h>\n#include <foundation/rle.h>\nvolatile unsigned status = 0xDEADBEEF;\n"
        src += arr("text", text) + arr("packed", packed)
        src += "static unsigned char work[900000] __attribute__((aligned(8))), a[4096], b[4096];\n"
        src += "#define TN %d\n#define PN %d\n" % (len(text), len(packed))
        src += r"""
static int eq(const unsigned char *x, const unsigned char *y, unsigned n) {
  for (unsigned i = 0; i < n; i++) if (x[i] != y[i]) return 0;
  return 1;
}
int main(void) {
  unsigned sz, step = 0;
#define CHECK(c) do { step++; if (!(c)) { status = step; return 1; } } while (0)
  sz = sizeof(a); CHECK(cpt_rle_compress(a, &sz, text, TN, 0, 0, 0, 0) == 0);
  unsigned c = sz; sz = sizeof(b);
  CHECK(cpt_rle_decompress(b, &sz, a, c, 0, 0) == 0 && sz == TN && eq(b, text, TN));
  CHECK(c < TN);
  sz = sizeof(a); int rc = cpt_lzma_decompress(a, &sz, packed, PN, work, sizeof(work)); if (rc) { status = 0x100 + (rc & 0xff); return 1; } CHECK(rc == 0 && sz == TN && eq(a, text, TN));
  sz = sizeof(b); CHECK(cpt_lzma_compress(b, &sz, text, TN, work, sizeof(work), 5, 4096) == 0);
  c = sz; unsigned char *z = b;
  unsigned n = sizeof(a); static unsigned char d[4096];
  n = sizeof(d); CHECK(cpt_lzma_decompress(d, &n, z, c, work, sizeof(work)) == 0 && n == TN && eq(d, text, TN));
  CHECK(c < TN / 2);
  status = 0;
  return 0;
}
""" % ()
        src = src.replace("%d", "%d")
        for opt in ("-O0", "-O1", "-O2", "-O3", "-Os"):
            with self.subTest(opt=opt):
                self.check(src, opt=opt, extra_sources=[LIB / "rle" / "rle.c", LIB / "lzma" / "lzma.c"] + [LIB / "lzma" / "vendor" / f for f in ("LzmaDec.c", "LzmaEnc.c", "LzFind.c", "CpuArch.c")],
                           cflags=INC + ["-DZ7_ST", "-I", str(LIB / "cc" / "include"), "-I", str(LIB / "lzma" / "vendor"), "-I", str(LIB / "lzma" / "compat")]
                           , frames=int(os.environ.get("FRAMES", "600")))


def load_tests(loader, tests, pattern):
    """Compiler's own tests live in test_cc.py: run only the ones defined here."""
    suite = unittest.TestSuite()
    for cls in (Crypt, Compress):
        for name in cls.__dict__:
            if name.startswith("test_"):
                suite.addTest(cls(name))
    return suite


if __name__ == "__main__":
    unittest.main()
