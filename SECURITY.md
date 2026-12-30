# Security Policy

## Reporting a Vulnerability

Please **do not** open public GitHub Issues or Discussions for suspected security vulnerabilities.

Use **GitHub Private Vulnerability Reporting** to submit a private advisory directly to the maintainers:

- **OveredV (Native PC Port, Recompiled Runtime, RSX/Audio/Net HLE, Self-Updater):**
  <https://github.com/shameless-vibecoder/OveredV/security/advisories/new>
- **OveredLink (Multiplayer Relay, ACV/ACVD World Servers, Web Portal, RPCN Patches):**
  <https://github.com/shameless-vibecoder/OveredLink/security/advisories/new>

Include in your report:
1. Affected release tag (for example `v0.9.15-beta`) or commit SHA, host OS, and title (`BLUS30516` or `BLUS31194`).
2. Minimal reproduction steps or malformed input/packet sample (tested locally, never against live public lobbies).
3. Impact assessment (memory corruption via untrusted network input, updater signature/hash verification bypass, path traversal in save/UGC/archive handling, or credential/IP leak).

## Supported Versions

| Version | Status |
|---|---|
| Latest published Beta / Release (`N`) | Supported |
| Immediate previous Beta / Release (`N-1`) | Supported (protocol compatibility window; security fixes ship on `N+1`) |
| Older `0.9.x` pre-releases | Unsupported — upgrade via in-app self-updater or GitHub Releases |

## Scope

### In Scope
- Untrusted network packet parsing in `port/acv_net.cpp` (RPCN v34 TLS/UDP, `PSNR` Independent relay, `OVRL` v1 relay, P2P `sys_net` UDP framing, ACV/ACVD World Mode Gate & FSDP frames, Regulation CDN container verification)
- In-app self-updater (`port/acv_updater.cpp`): HTTPS transport, `SHA256SUMS.txt` verification, archive extraction, and atomic binary swap
- Custom server bookmark profile handling (`servers.ini`, pinned World `PublicKey.pem` isolation, diagnostic log redaction)
- Save data / UGC / emblem / UNAC import boundaries where malformed peer blobs cross into host C++ HLE code

### Out of Scope
- Local self-inflicted crashes caused by intentionally corrupting your own local game disc files (`PS3_GAME/USRDIR`) or passing developer-only debug environment variables
- Denials of service against public `overed.link` servers (always test network findings against a local self-hosted `OveredLink` instance)

## Coordinated Disclosure

- **Initial acknowledgement:** Target within **72 hours**.
- **Remediation & credit:** Fixes ship in the next tagged release alongside a GitHub Security Advisory (crediting the reporter unless anonymity is requested).
