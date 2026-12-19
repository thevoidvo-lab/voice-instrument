@file:JvmName("VoiceInstrument")

package app.voidvo.voiceinstrument

import android.app.Application
import android.content.Context
import android.media.AudioManager
import app.valenced.plugins.PluginScope
import app.valenced.plugins.plugin
import app.valenced.xposed.api.registerNativeMethod
import org.json.JSONArray
import org.json.JSONObject

/*
 * Voice Instrument
 *
 * Discord records the mic in C++ through OpenSL ES. libvoiceinstrument.so patches OpenSL's
 * recorder buffer queue so our synthesised piano/guitar/drum audio is mixed into the mic
 * stream — everyone in the call hears you play. The space/mic model in native C shapes it
 * to sound like it's played somewhere real.
 *
 * This Kotlin side loads the library, keeps the settings, renders the synth, and exposes
 * everything to the Discord-component sheet through native bridge methods.
 */

private val hooks = mutableListOf<Any>()

// Persistent settings in SharedPreferences.
private const val PREFS = "voidvo.voiceinstrument"
private var prefs: android.content.SharedPreferences? = null

private var state = InstSettings()

private fun load(ctx: Application) {
    val p = ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
    prefs = p
    state = state.copy(
        instrument = p.getInt("instrument", 0),
        distance = p.getFloat("distance", 0.25f),
        room = p.getFloat("room", 0.35f),
        mic = p.getFloat("mic", 0.6f),
        volume = p.getFloat("volume", 0.9f),
        monitor = false,
    )
}

private fun save() {
    prefs?.edit()?.apply {
        putInt("instrument", state.instrument)
        putFloat("distance", state.distance)
        putFloat("room", state.room)
        putFloat("mic", state.mic)
        putFloat("volume", state.volume)
    }?.apply()
}

private fun applyState(s: InstSettings) {
    state = s
    Engine.apply(s)
    save()
}

private var inCall = false
private var appCtx: Application? = null

private fun jsonState(): String {
    val o = JSONObject()
    o.put("instrument", state.instrument)
    o.put("distance", state.distance.toDouble())
    o.put("room", state.room.toDouble())
    o.put("mic", state.mic.toDouble())
    o.put("volume", state.volume.toDouble())
    o.put("monitor", Monitor.on)
    o.put("inCall", inCall)
    o.put("native", Native.statusSafe())
    o.put("activeVoices", if (Native.loaded) runCatching { Native.activeVoices() }.getOrDefault(0) else 0)
    return o.toString()
}

@Suppress("UNUSED")
val voiceInstrument = plugin {
    start {
        val abi = if (android.os.Process.is64Bit()) "arm64-v8a" else "armeabi-v7a"
        val lib = java.io.File(pluginDir, "assets/lib/$abi/libvoiceinstrument.so")
        val result = if (lib.isFile) Native.loadAndInstall(lib.absolutePath) else "missing ${lib.path}"
        log.i("Voice Instrument ${manifest.version}: native $result", null)

        withAppContext { ctx ->
            val app = (ctx.applicationContext ?: ctx) as? Application ?: return@withAppContext
            appCtx = app
            load(app)
            Engine.apply(state)
            Engine.start()
        }

        // Discord puts the phone in "communication" mode for the length of a call.
        hooks += de.robv.android.xposed.XposedBridge.hookAllMethods(
            AudioManager::class.java,
            "setMode",
            object : de.robv.android.xposed.XC_MethodHook() {
                override fun afterHookedMethod(param: XC_MethodHook.MethodHookParam) {
                    val mode = param.args.getOrNull(0) as? Int ?: return
                    val now = mode == AudioManager.MODE_IN_COMMUNICATION || mode == AudioManager.MODE_IN_CALL
                    if (now && !inCall) {
                        inCall = true
                        Engine.start()
                    } else if (!now && inCall) {
                        inCall = false
                        Engine.allOff()
                        if (Native.loaded) runCatching { Native.mixClear() }
                    }
                }
            },
        )

        val id = manifest.id

        // Settings the JS sheet reads and changes.
        registerNativeMethod("$id.state") { _ -> jsonState() }
        registerNativeMethod("$id.set") { args ->
            val list = args as? List<*> ?: emptyList<Any?>()
            val which = list.getOrNull(0)?.toString() ?: ""
            val v = (list.getOrNull(1) as? Number)?.toFloat() ?: 0f
            val b = list.getOrNull(1) == true
            val next = when (which) {
                "instrument" -> state.copy(instrument = ((list.getOrNull(1) as? Number)?.toInt() ?: 0).coerceIn(0, 2))
                "distance" -> state.copy(distance = v.coerceIn(0f, 1f))
                "room" -> state.copy(room = v.coerceIn(0f, 1f))
                "mic" -> state.copy(mic = v.coerceIn(0f, 1f))
                "volume" -> state.copy(volume = v.coerceIn(0f, 1.5f))
                "monitor" -> {
                    val ctx = appCtx
                    if (ctx != null) {
                        val ok = Monitor.setOn(ctx, b)
                        if (!ok) return@registerNativeMethod "Connect headphones first, so your playing doesn't echo into the call."
                    }
                    state.copy(monitor = b)
                }
                else -> state
            }
            applyState(next)
            ""
        }

        // Note events from the keyboard UI. instrument: 0 piano, 1 guitar, 2 drums.
        registerNativeMethod("$id.note") { args ->
            val list = args as? List<*> ?: emptyList<Any?>()
            val on = list.getOrNull(0) == true
            val inst = ((list.getOrNull(1) as? Number)?.toInt() ?: state.instrument).coerceIn(0, 2)
            val midi = (list.getOrNull(2) as? Number)?.toFloat() ?: 60f
            val vel = (list.getOrNull(3) as? Number)?.toFloat() ?: 0.85f
            if (on) Engine.noteOn(inst, midi, vel.coerceIn(0.05f, 1f)) else Engine.noteOff(inst, midi)
            ""
        }
        registerNativeMethod("$id.allOff") { _ ->
            Engine.allOff()
            ""
        }
        registerNativeMethod("$id.status") { _ ->
            mapOf(
                "native" to Native.statusSafe(),
                "inCall" to inCall,
                "recorders" to (if (Native.loaded) runCatching { Native.recorders() }.getOrDefault(-1) else -1),
                "activeVoices" to (if (Native.loaded) runCatching { Native.activeVoices() }.getOrDefault(-1) else -1),
            )
        }
    }

    stop {
        hooks.forEach { runCatching { (it as de.robv.android.xposed.XC_MethodHook.Unhook?).unhook() } }
        hooks.clear()
        Engine.stop()
        Monitor.setOn(appCtx ?: return@stop, false)
        inCall = false
        log.i("Voice Instrument unloaded", null)
    }
}
