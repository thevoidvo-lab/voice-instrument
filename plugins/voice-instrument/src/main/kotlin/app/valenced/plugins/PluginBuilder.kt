package app.valenced.plugins

import app.valenced.Logger
import app.valenced.core.Version
import java.io.File

/**
 * Compile-time stubs for Valenced's native plugin API. The host app provides the real classes
 * at runtime; these exist only so the plugin compiles without the private package registry.
 * File/class names and signatures mirror the public API (Plugin.kt, PluginBuilder.kt,
 * PluginScope.kt, Utils.kt) so the compiled bytecode links against the real host API.
 */

@Suppress("UNUSED_PARAMETER")
class PluginManifest {
    val id: String = ""
    val name: String = ""
    val description: String = ""
    val author: String = ""
    val version: Version = Version()
}

class PluginBuilder {
    fun start(block: PluginScope.() -> Unit) {}
    fun stop(block: PluginScope.() -> Unit) {}
}

fun plugin(block: PluginBuilder.() -> Unit): PluginBuilder {
    val builder = PluginBuilder()
    builder.block()
    return builder
}

interface PluginScope : app.valenced.xposed.api.HostScope {
    val log: Logger
    val manifest: PluginManifest
    val pluginDir: File
}
