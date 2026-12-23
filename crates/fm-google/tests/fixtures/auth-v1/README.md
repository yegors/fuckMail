# OAuth test key

The RSA DER private keys in this directory were generated solely to sign synthetic JWTs in tests. They are intentionally public test material, have no Google or account access, and must never be used outside tests. `jwks.json` is the public key of `synthetic-rsa-private.der`; `synthetic-rsa-1024-private.der` is a key too small to be accepted. Tests build fixed synthetic claims in memory; no real ID, access or refresh token is present.

The tests cover signatures, nonce/state/PKCE, subject/audience/issuer/time checks, callback handling, scope reporting, refresh coordination and keychain namespace isolation. They do not exercise live Google consent or refresh, or a locked OS keychain.
