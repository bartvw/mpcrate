# Provenance of this copy of speexdsp 1.2.1 (resampler only)

Fetched 2026-12-05. Only the resampler files were copied from the release tarball, unmodified, except `include/speex/speexdsp_config_types.h`. That file is written by hand to replace the one autoconf would generate, and has 4 typedefs.

## Tarball `speexdsp-1.2.1.tar.gz`

SHA256 `8c777343e4a6399569c72abc38a95b24db56882c83dbdb6c6424a5f4aeb54d3d`

Verified through three independent channels:

1. **Debian bookworm source archive** (`speexdsp_1.2.1.orig.tar.gz` from `speexdsp 1.2.1-1`). The archive's InRelease file has a good signature from the Debian Stable Release Key (12/bookworm) and the Debian Archive Automatic Signing Key (12/bookworm). apt checked the file hashes against that signed index.
2. **Upstream signature.** `speexdsp_1.2.1.orig.tar.gz.asc` has a good signature from key `D89B52F4A6B505890349ED5E127B10EED8765B47` (Tristan Matthews), using the signing key that Debian ships in `debian/upstream/signing-key.asc`. That copy of the key shows an expiry date of 2021, earlier than the 2022 signature, so this channel is the weakest of the three.
3. **xiph.org.** `https://downloads.xiph.org/releases/speex/speexdsp-1.2.1.tar.gz` is byte-identical, and its `SHA256SUMS.txt` lists the same hash.

## Files (SHA256, identical to the tarball)

```
2654a4264b2bfe298dedc508748d140111840c315cc8eb646a3a68c13fa75b01  COPYING
6e5a9d92c5f9ccd28fe0b15ad59443fbf435bfc6ab2221f532006d3717ddf642  AUTHORS
c28fabfc082d0e7634eb678e2e3a2bc091148bbb8324e3d06669c9a9faf6793a  libspeexdsp/resample.c
860b5b49665fae12fc143d048aca7575832d7e9db7b15a690ec29ced2d4fcc6e  libspeexdsp/resample_neon.h
102f6a14a95f8ae0bcfc69270f3a9e3fbba08b63bba688ca524f71e3faa48c23  libspeexdsp/arch.h
7e439ec0dd30c32216b3ced17135f8992e5aaf53389d3f5996a7d900c453e65f  include/speex/speex_resampler.h
4f97187c057fd8493c787f2526752859cf57007d50fef8d2e03c9b79b2fed490  include/speex/speexdsp_types.h
```

Licence: BSD-style, see COPYING.
