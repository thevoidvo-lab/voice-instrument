package app.valenced

/** Compile-time stub for Valenced's Logger; matches Logger.i(msg, throwable). */
@Suppress("UNUSED_PARAMETER")
class Logger(private val namespace: String?) {
    fun v(msg: String, t: Throwable? = null) {}
    fun d(msg: String, t: Throwable? = null) {}
    fun i(msg: String, t: Throwable? = null) {}
    fun w(msg: String, t: Throwable? = null) {}
    fun e(msg: String, t: Throwable? = null) {}
}
