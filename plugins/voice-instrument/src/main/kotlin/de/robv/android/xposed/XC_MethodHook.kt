package de.robv.android.xposed

import java.lang.reflect.Member

/** Compile-time stub of XposedBridge's XC_MethodHook. Fields use @JvmField to match the real Java class. */
abstract class XC_MethodHook {
    open class MethodHookParam {
        @JvmField var args: Array<Any?> = emptyArray()
        @JvmField var result: Any? = null
        @JvmField var throwable: Throwable? = null
        @JvmField var method: Member? = null
        @JvmField var thisObject: Any? = null
    }

    open class Unhook {
        fun unhook() {}
    }

    @Throws(Throwable::class)
    protected open fun beforeHookedMethod(param: MethodHookParam) {}
    @Throws(Throwable::class)
    protected open fun afterHookedMethod(param: MethodHookParam) {}
}
