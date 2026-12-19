package app.voidvo.voiceinstrument

/** Bridge to libvoiceinstrument.so (OpenSL ES mic hook + synth + space/mic model). */
object Native {
    @Volatile var loaded = false
        private set
    @Volatile var installResult = "not loaded"
        private set

    /** Loads the library here so it binds to the plugin's class loader, then installs the hook. */
    fun loadAndInstall(path: String): String {
        installResult = runCatching {
            System.load(path)
            loaded = true
            install()
        }.getOrElse { "load failed: $it" }
        return installResult
    }

    fun statusSafe(): String =
        if (loaded) runCatching { status() }.getOrElse { "status failed: $it" } else installResult

    @JvmStatic external fun install(): String
    @JvmStatic external fun status(): String
    @JvmStatic external fun recorders(): Int
    @JvmStatic external fun initEngine()
    @JvmStatic external fun setParams(distance: Float, room: Float, mic: Float, volume: Float)
    @JvmStatic external fun noteOn(instrument: Int, midi: Float, velocity: Float)
    @JvmStatic external fun noteOff(instrument: Int, midi: Float)
    @JvmStatic external fun allOff()
    @JvmStatic external fun resetFx()
    @JvmStatic external fun activeVoices(): Int
    @JvmStatic external fun render(out: FloatArray, frames: Int): Int
    @JvmStatic external fun mixPush(samples: FloatArray, n: Int): Int
    @JvmStatic external fun mixPending(): Int
    @JvmStatic external fun mixClear()
    @JvmStatic external fun mixVolume(volume: Float)
    @JvmStatic external fun setMonitor(on: Boolean)
    @JvmStatic external fun readMonitor(out: FloatArray, maxBacklog: Int): Int
    @JvmStatic external fun setMixRate(rate: Int)
    @JvmStatic external fun mixRate(): Int
}
