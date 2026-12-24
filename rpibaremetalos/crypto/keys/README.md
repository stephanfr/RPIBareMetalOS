# Signing keys

`test_signing_key.pem` is the **test** key, committed on purpose so CI and local builds can sign images.  Anyone can sign
with it, so a build that trusts it is in effect unsigned.

A release key never goes here, or anywhere in the repository.
