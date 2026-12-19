package de.robv.android.xposed

/** Compile-time stub of XposedBridge's static hook methods. */
object XposedBridge {
    @JvmStatic
    fun hookAllMethods(hookClass: Class<*>, methodName: String, callback: XC_MethodHook): XC_MethodHook.Unhook =
        XC_MethodHook.Unhook()
}
