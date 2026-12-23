# Changelog

## 0.2.0 (unreleased)

- Add typed runtime tool binding via `ToolSpec::bind`, including schema inference and named argument decoding.
- Keep native function invocation independent from serialization; support non-serializable objects, native references, move-only values, and regular or void return types.
- Add the default JSON serializer policy and pluggable serializers with custom input/output representations. Filter native-only and non-JSON tools from the model-facing tool list.
- Add shorthand parameter schemas via `lct::type<T>()` and customizable `parameter_schema<T>` traits.
- Preserve the documented raw JSON tool registration and static `LCT_TOOL` APIs.
- Export a versioned CMake package and correct pkg-config version and install metadata.
- Add mandatory CI test and install-consumer gates; require validated annotated, version-matching release tags.
- Defer distro packaging automation to a separate packaging update.

## 0.1.0

- Initial release tag.
