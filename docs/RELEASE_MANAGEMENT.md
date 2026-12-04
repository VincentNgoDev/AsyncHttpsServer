# Release Management

## Independent versioning

AsyncHttpsServer follows Semantic Versioning in this repository. Its initial version is `0.1.0`; releases use Core-owned tags (`vMAJOR.MINOR.PATCH`), changelog entries, roadmap, and release schedule. Core version changes are decided and released independently from AsyncHttpsJsonAdapter. There is no lockstep versioning requirement.

AsyncHttpsServer has no dependency on AsyncHttpsJsonAdapter. The optional Adapter may depend on a specifically declared Core version, but the Core never imports, links, packages, or tests against the Adapter.

## Compatibility evidence

The Core release documents its own Arduino-ESP32 and board qualification in [Board Compatibility](BOARD_COMPATIBILITY.md). An Adapter compatibility claim is maintained by the Adapter repository and is not implied by a Core release. New Core versions do not automatically become supported by an existing Adapter version.

## Release records

- Maintain this repository's `CHANGELOG.md`, roadmap, and release schedule independently.
- Create Core tags and releases only from this repository after its own release qualification and owner approval.
- Do not create, move, or require an Adapter tag as a side effect of a Core release.
- Keep generated documentation packages as CI artifacts; do not commit generated Doxygen HTML to the source tree.
