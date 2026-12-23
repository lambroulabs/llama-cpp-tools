# Changelog

## 0.2.0 (unreleased)

- Add typed runtime tool binding via `ToolSpec::bind`, including schema inference and named argument decoding.
- Add shorthand parameter schemas via `lct::type<T>()` and customizable `parameter_schema<T>` traits.
- Preserve the documented raw JSON tool registration and static `LCT_TOOL` APIs.
- Export a versioned CMake package and correct pkg-config version and install metadata.
- Add mandatory CI test and install-consumer gates; require validated annotated, version-matching release tags.
- Defer distro packaging automation to a separate packaging update.

## 0.1.0

- Initial release tag.
