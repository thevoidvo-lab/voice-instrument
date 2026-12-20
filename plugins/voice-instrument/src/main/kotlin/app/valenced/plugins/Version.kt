package app.valenced.plugins

/**
 * Compile-time stub of Valenced's Version.
 *
 * The real class lives in package `app.valenced.plugins` (core/src/commonMain/.../plugins/Version.kt),
 * NOT `app.valenced.core`. The host provides the real implementation at runtime; this stub exists only
 * so the plugin compiles without the private Maven registry. Keeping the fully-qualified name identical
 * is what makes compiled call sites such as `PluginManifest.getVersion()`
 * (`getVersion()Lapp/valenced/plugins/Version;`) link against the host's real method instead of throwing
 * `NoSuchMethodError`.
 */
@Suppress("UNUSED_PARAMETER")
class Version {
    override fun toString(): String = "0.0.0"
}
