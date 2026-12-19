package app.valenced.xposed.api

import android.app.Activity
import android.content.Context
import app.valenced.plugins.PluginScope

/** Compile-time stub of Valenced's HostScope + registerNativeMethod. */
interface HostScope {
    fun withAppContext(block: (Context) -> Unit)
    fun withAppActivity(block: (Activity) -> Unit)
}

fun HostScope.registerNativeMethod(name: String, handler: (args: List<Any?>) -> Any?) {}
