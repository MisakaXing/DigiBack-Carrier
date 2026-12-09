# R29 source snapshot (2026.12.09-29)

The Qt sources are from the on-board R29 build tree. The appliance and web
helpers are from the running release. The installed viewer and its settings
helper had these SHA-256 digests:

- phaseone-viewer: 3e19db884aa8401fcdadf6bf1800857768e882da1cd174082bbc98a2a78c8c2f
- settings-service.py: b803df02a77da9c3fdce123c8bf2d1cf13d3311bbbe5a41106cfc1195d0231f5
- release manifest: 3abbec022ffbe0f803dfa7af6899c907a79e84321d8aceec7b19dd190b57e795

R29 makes the first Wireless page paint independent of radio queries and
starts the two-stage About probe at viewer startup. The snapshot also includes
the inherited album, display and touch work and the deployed web assets.

The installed shared SD/CLI update implementation is archived in
\`modules/updater/v2\`. Its release adapters are under \`v2/release-tools\`;
the older development/package scripts retain their existing interface. The release-bundled experimental Xorg file is intentionally omitted: the
verified R29 host kept its original always-flip configuration. No firmware
image or installer was run as part of this source sync.

The inherited capture binaries were not rebuilt for R29. This is a source
sync, not a byte-for-byte rebuild or a claim about the source commit of
the inherited binaries. Local-only backend edits, board state, credentials,
generated captures and untracked optional binary assets are not included.
The on-board build file referred to a capture-lifecycle test source not
present in the recovered tree; the test is registered only when that
source is available.
