# Security

Canivete installs updates by itself, so its update path matters: every release is checked against a
SHA-256 hash and an ECDSA signature made with an offline key before it is installed (see
`src/update.cpp`).

If you find a security problem (for example a way to make installed copies run a file that was not
signed, or a way to read the saved upload secrets), please report it privately through
[GitHub's private vulnerability reporting](https://github.com/henriquevlopes/canivete/security/advisories/new),
not in a public issue. You will get an answer as soon as possible.

Only the latest release is supported.
