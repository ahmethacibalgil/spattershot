# Security

Please report security problems privately: open the [Security tab](https://github.com/ahmethacibalgil/spattershot/security/advisories/new) and choose **Report a vulnerability**. Do not open a public issue for them.

Say which version and system you use, and how to reproduce the problem. Do not attach a screenshot that still shows real secrets.

Only the latest release gets fixes.

## What counts

- SpatterShot opens a network connection.
- A redacted area can be recovered from an exported image.
- An exported image keeps metadata or hidden pixels from the original.
- A file or path makes SpatterShot run something it should not.

Automatic detection does not find every secret, so check each picture before you share it. A missed secret is a normal bug: open a public issue with a made-up example.
